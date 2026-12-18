// The app's side of the Live Activity (TolgaLiveShared.swift): started, moved on and ended from
// TolgaIOS.mm, as what the computer plays changes (TolgaLiveActivity's two class methods are
// declared there by hand: their Objective-C names are the ones below).
import ActivityKit
import Foundation

@objc(TolgaLiveActivity)
public final class TolgaLiveActivity: NSObject {
    // What the computer plays now: the activity starts, or moves on to it.
    @objc(show:subtitle:paused:position:duration:commandUrl:playLabel:pauseLabel:)
    public static func show(_ title: String, subtitle: String, paused: Bool, position: Double, duration: Double,
                            commandUrl: String, playLabel: String, pauseLabel: String) {
        guard #available(iOS 17.0, *) else { return }   // (its buttons need iOS 17)
        guard ActivityAuthorizationInfo().areActivitiesEnabled else {
            NSLog("[live] Live Activities are off for Tolga Player (Settings > Tolga Player)")
            return
        }
        let state = TolgaRemoteAttributes.ContentState(
            title: title, subtitle: subtitle, paused: paused, position: position, positionDate: Date(),
            duration: duration, commandUrl: commandUrl, playLabel: playLabel, pauseLabel: pauseLabel)
        // (a film that runs out with no word from here: shown as old, then gone)
        let stale: Date? = !paused && duration > position ? Date().addingTimeInterval(duration - position + 60) : nil
        let content = ActivityContent(state: state, staleDate: stale)
        Task {
            if let activity = Activity<TolgaRemoteAttributes>.activities.first {
                await activity.update(content)
            } else {
                do {
                    _ = try Activity.request(attributes: TolgaRemoteAttributes(), content: content, pushType: nil)
                    NSLog("[live] started: %@", title)
                } catch {
                    NSLog("[live] couldn't start: %@", error.localizedDescription)
                }
            }
        }
    }

    // Nothing plays there any more (or this phone plays, or it went off): gone.
    @objc(end)
    public static func end() {
        guard #available(iOS 17.0, *) else { return }
        let all = Activity<TolgaRemoteAttributes>.activities
        if all.isEmpty { return }
        Task {
            for activity in all { await activity.end(nil, dismissalPolicy: .immediate) }
            NSLog("[live] ended")
        }
    }

    // The same while iOS ends the app: waited for (a moment at most), as it may not run later.
    @objc(endNow)
    public static func endNow() {
        guard #available(iOS 17.0, *) else { return }
        let all = Activity<TolgaRemoteAttributes>.activities
        if all.isEmpty { return }
        let done = DispatchSemaphore(value: 0)
        Task.detached {
            for activity in all { await activity.end(nil, dismissalPolicy: .immediate) }
            done.signal()
        }
        _ = done.wait(timeout: .now() + 1.0)
        NSLog("[live] ended (the app ends)")
    }
}
