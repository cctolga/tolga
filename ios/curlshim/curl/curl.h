#pragma once
// iOS: the few libcurl calls src/OpenSubtitles.cpp makes, done with NSURLSession (CurlShim.mm).
// iOS has no libcurl, and building one (with its TLS) for a handful of HTTPS requests isn't
// worth it: the system's own networking knows the certificates, proxies and VPNs already.
#include <cstddef>

typedef void CURL;
struct curl_slist {
    char* data;
    curl_slist* next;
};

typedef enum { CURLE_OK = 0, CURLE_FAILED_INIT = 2, CURLE_COULDNT_CONNECT = 7, CURLE_OPERATION_TIMEDOUT = 28,
               CURLE_SSL_CONNECT_ERROR = 35, CURLE_RECV_ERROR = 56 } CURLcode;
typedef enum {
    CURLOPT_URL, CURLOPT_HTTPHEADER, CURLOPT_USERAGENT, CURLOPT_FOLLOWLOCATION, CURLOPT_TIMEOUT,
    CURLOPT_CONNECTTIMEOUT, CURLOPT_ACCEPT_ENCODING, CURLOPT_WRITEFUNCTION, CURLOPT_WRITEDATA,
    CURLOPT_POST, CURLOPT_POSTFIELDS, CURLOPT_POSTFIELDSIZE, CURLOPT_CAINFO, CURLOPT_NOSIGNAL
} CURLoption;
typedef enum { CURLINFO_RESPONSE_CODE } CURLINFO;

CURL* curl_easy_init(void);
CURLcode curl_easy_setopt(CURL* curl, int option, ...);  // (int: va_start needs an unpromoted type)
CURLcode curl_easy_perform(CURL* curl);
CURLcode curl_easy_getinfo(CURL* curl, int info, ...);
void curl_easy_cleanup(CURL* curl);
const char* curl_easy_strerror(CURLcode code);
curl_slist* curl_slist_append(curl_slist* list, const char* text);
void curl_slist_free_all(curl_slist* list);
