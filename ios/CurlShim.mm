// The libcurl calls of src/OpenSubtitles.cpp on NSURLSession (see curlshim/curl/curl.h).
// Each perform() is one blocking request, as with curl: OpenSubtitles calls it on its worker thread.

#include <curl/curl.h>

#import <Foundation/Foundation.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
typedef size_t (*WriteFn)(char*, size_t, size_t, void*);

struct CurlHandle {
    std::string url, userAgent, postFields;
    std::vector<std::string> headers;
    bool post = false;
    bool followLocation = true;
    long timeout = 60, connectTimeout = 30;
    WriteFn write = nullptr;
    void* writeData = nullptr;
    long responseCode = 0;
};
}  // namespace

CURL* curl_easy_init(void) { return new CurlHandle; }

void curl_easy_cleanup(CURL* curl) { delete static_cast<CurlHandle*>(curl); }

CURLcode curl_easy_setopt(CURL* curl, int option, ...) {
    CurlHandle* h = static_cast<CurlHandle*>(curl);
    if (!h) return CURLE_FAILED_INIT;
    va_list ap;
    va_start(ap, option);
    switch (option) {
    case CURLOPT_URL: h->url = va_arg(ap, const char*); break;
    case CURLOPT_USERAGENT: h->userAgent = va_arg(ap, const char*); break;
    case CURLOPT_HTTPHEADER:
        h->headers.clear();
        for (curl_slist* l = va_arg(ap, curl_slist*); l; l = l->next) h->headers.push_back(l->data);
        break;
    case CURLOPT_FOLLOWLOCATION: h->followLocation = va_arg(ap, long) != 0; break;
    case CURLOPT_TIMEOUT: h->timeout = va_arg(ap, long); break;
    case CURLOPT_CONNECTTIMEOUT: h->connectTimeout = va_arg(ap, long); break;
    case CURLOPT_WRITEFUNCTION: h->write = va_arg(ap, WriteFn); break;
    case CURLOPT_WRITEDATA: h->writeData = va_arg(ap, void*); break;
    case CURLOPT_POST: h->post = va_arg(ap, long) != 0; break;
    case CURLOPT_NOSIGNAL: (void)va_arg(ap, long); break;
    case CURLOPT_POSTFIELDS: h->postFields = va_arg(ap, const char*); break;
    case CURLOPT_POSTFIELDSIZE: {
        const long n = va_arg(ap, long);
        if (n >= 0 && size_t(n) < h->postFields.size()) h->postFields.resize(size_t(n));
        break;
    }
    case CURLOPT_ACCEPT_ENCODING:  // NSURLSession takes gzip on its own
    case CURLOPT_CAINFO:           // and the system's certificates
        (void)va_arg(ap, const char*);
        break;
    default: break;
    }
    va_end(ap);
    return CURLE_OK;
}

CURLcode curl_easy_perform(CURL* curl) {
    CurlHandle* h = static_cast<CurlHandle*>(curl);
    if (!h || h->url.empty()) return CURLE_FAILED_INIT;
    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:h->url.c_str()]];
        if (!url) return CURLE_FAILED_INIT;
        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url];
        req.timeoutInterval = double(h->connectTimeout > 0 ? h->connectTimeout : 30);
        req.HTTPMethod = h->post ? @"POST" : @"GET";
        if (!h->userAgent.empty())
            [req setValue:[NSString stringWithUTF8String:h->userAgent.c_str()] forHTTPHeaderField:@"User-Agent"];
        for (const std::string& line : h->headers) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string value = line.substr(colon + 1);
            while (!value.empty() && value.front() == ' ') value.erase(0, 1);
            NSString* name = [NSString stringWithUTF8String:line.substr(0, colon).c_str()];
            NSString* v = [NSString stringWithUTF8String:value.c_str()];
            if (name && v) [req setValue:v forHTTPHeaderField:name];
        }
        if (h->post) req.HTTPBody = [NSData dataWithBytes:h->postFields.data() length:h->postFields.size()];

        NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = double(h->connectTimeout > 0 ? h->connectTimeout : 30);
        cfg.timeoutIntervalForResource = double(h->timeout > 0 ? h->timeout : 60);
        NSURLSession* session = [NSURLSession sessionWithConfiguration:cfg];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block NSData* body = nil;
        __block NSInteger status = 0;
        __block NSError* failure = nil;
        NSURLSessionDataTask* task = [session dataTaskWithRequest:req
                                                completionHandler:^(NSData* d, NSURLResponse* r, NSError* e) {
            body = d;
            failure = e;
            if ([r isKindOfClass:[NSHTTPURLResponse class]]) status = ((NSHTTPURLResponse*)r).statusCode;
            dispatch_semaphore_signal(done);
        }];
        [task resume];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        [session finishTasksAndInvalidate];

        h->responseCode = long(status);
        if (failure) {
            std::fprintf(stderr, "[net] %s: %s\n", h->url.c_str(), failure.localizedDescription.UTF8String);
            if (failure.code == NSURLErrorTimedOut) return CURLE_OPERATION_TIMEDOUT;
            if (failure.code == NSURLErrorSecureConnectionFailed || failure.code == NSURLErrorServerCertificateUntrusted)
                return CURLE_SSL_CONNECT_ERROR;
            return CURLE_COULDNT_CONNECT;
        }
        if (h->write && body.length > 0) {
            char* bytes = const_cast<char*>(static_cast<const char*>(body.bytes));
            if (h->write(bytes, 1, body.length, h->writeData) != body.length) return CURLE_RECV_ERROR;
        }
    }
    return CURLE_OK;
}

CURLcode curl_easy_getinfo(CURL* curl, int info, ...) {
    CurlHandle* h = static_cast<CurlHandle*>(curl);
    if (!h) return CURLE_FAILED_INIT;
    va_list ap;
    va_start(ap, info);
    if (info == CURLINFO_RESPONSE_CODE) *va_arg(ap, long*) = h->responseCode;
    va_end(ap);
    return CURLE_OK;
}

const char* curl_easy_strerror(CURLcode code) {
    switch (code) {
    case CURLE_OK: return "No error";
    case CURLE_COULDNT_CONNECT: return "Couldn't connect to server";
    case CURLE_OPERATION_TIMEDOUT: return "Timeout was reached";
    case CURLE_SSL_CONNECT_ERROR: return "SSL connect error";
    case CURLE_RECV_ERROR: return "Failure when receiving data";
    default: return "Failed";
    }
}

curl_slist* curl_slist_append(curl_slist* list, const char* text) {
    curl_slist* item = new curl_slist{strdup(text ? text : ""), nullptr};
    if (!list) return item;
    curl_slist* last = list;
    while (last->next) last = last->next;
    last->next = item;
    return list;
}

void curl_slist_free_all(curl_slist* list) {
    while (list) {
        curl_slist* next = list->next;
        std::free(list->data);
        delete list;
        list = next;
    }
}
