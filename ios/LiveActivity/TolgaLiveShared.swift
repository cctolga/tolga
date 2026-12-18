// The computer's film on the lock screen and in the Dynamic Island (a Live Activity), with its
// buttons. Built into both the app and its widget extension: the activity's data and the
// buttons' intents (iOS runs those in the app, woken in the background if need be).
//
// The buttons send the computer's remote commands themselves (POST <its address>/cmd, as the
// app's remote page does) and move the activity on: iOS lets the app ask the computer nothing
// while it is in the background, so the bar runs on its own clock, from where it last knew.
import ActivityKit
import AppIntents
import Foundation

@available(iOS 16.1, *)
struct TolgaRemoteAttributes: ActivityAttributes {
    struct ContentState: Codable, Hashable {
        var title: String          // the film
        var subtitle: String       // "Playing on <computer>" (in the app's language)
        var paused: Bool
        var position: Double       // where it was, seconds...
        var positionDate: Date     // ... at this moment
        var duration: Double       // its length (0 not known)
        var commandUrl: String     // http://<ip>:<port>/<secret>/cmd
        var playLabel: String      // the buttons' names for VoiceOver, in the app's language
        var pauseLabel: String

        // where it is now (it runs on while it plays)
        func now(_ at: Date = Date()) -> Double {
            let p = paused ? position : position + at.timeIntervalSince(positionDate)
            return duration > 0 ? min(max(p, 0), duration) : max(p, 0)
        }
        // when it would have started, playing straight through (for the bar and the clock)
        var startDate: Date { positionDate.addingTimeInterval(-position) }
    }
}

// ---------------------------------------------------------------- the buttons

@available(iOS 17.0, *)
enum TolgaRemoteCommand {
    // a command to the computer (its answer is "204 No Content")
    static func send(_ url: String, _ command: String, _ value: String? = nil) async -> Bool {
        guard let u = URL(string: url) else { return false }
        var req = URLRequest(url: u, timeoutInterval: 4)
        req.httpMethod = "POST"
        req.setValue("application/x-www-form-urlencoded", forHTTPHeaderField: "Content-Type")
        var body = "c=" + command
        if let v = value { body += "&v=" + (v.addingPercentEncoding(withAllowedCharacters: .alphanumerics) ?? v) }
        req.httpBody = body.data(using: .utf8)
        do {
            let (_, response) = try await URLSession.shared.data(for: req)
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            NSLog("[live] %@ %@: %ld", command, value ?? "", status)
            return status == 204 || status == 200
        } catch {
            NSLog("[live] %@ %@: %@", command, value ?? "", error.localizedDescription)
            return false
        }
    }

    // the activity moved on as the command will move the film
    static func update(_ change: (inout TolgaRemoteAttributes.ContentState) -> Void) async {
        for activity in Activity<TolgaRemoteAttributes>.activities {
            var s = activity.content.state
            change(&s)
            await activity.update(ActivityContent(state: s, staleDate: nil))
        }
    }
}

@available(iOS 17.0, *)
struct TolgaToggleIntent: LiveActivityIntent {
    static var title: LocalizedStringResource = "Play or Pause"
    static var isDiscoverable: Bool = false
    @Parameter(title: "Address") var url: String

    init() {}
    init(url: String) { self.url = url }

    func perform() async throws -> some IntentResult {
        if await TolgaRemoteCommand.send(url, "toggle") {
            await TolgaRemoteCommand.update { s in
                let at = Date()
                s.position = s.now(at)
                s.positionDate = at
                s.paused.toggle()
            }
        }
        return .result()
    }
}

@available(iOS 17.0, *)
struct TolgaSeekIntent: LiveActivityIntent {
    static var title: LocalizedStringResource = "Skip"
    static var isDiscoverable: Bool = false
    @Parameter(title: "Address") var url: String
    @Parameter(title: "Seconds") var seconds: Int

    init() {}
    init(url: String, seconds: Int) {
        self.url = url
        self.seconds = seconds
    }

    func perform() async throws -> some IntentResult {
        if await TolgaRemoteCommand.send(url, "seek", String(seconds)) {
            await TolgaRemoteCommand.update { s in
                let at = Date()
                var p = s.now(at) + Double(seconds)
                if s.duration > 0 { p = min(p, s.duration) }
                s.position = max(p, 0)
                s.positionDate = at
            }
        }
        return .result()
    }
}
