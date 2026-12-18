// The widget extension: how the computer's film looks on the lock screen and in the Dynamic
// Island (the data and the buttons are TolgaLiveShared.swift's).
import ActivityKit
import AppIntents
import SwiftUI
import WidgetKit

private let teal = Color(red: 43 / 255, green: 212 / 255, blue: 205 / 255)
private let tealInk = Color(red: 0, green: 22 / 255, blue: 21 / 255)

@main
struct TolgaLiveWidgets: WidgetBundle {
    var body: some Widget {
        TolgaRemoteLiveActivity()
    }
}

// "1:02:03" / "4:05"
private func clock(_ seconds: Double) -> String {
    let s = Int(max(seconds, 0).rounded(.down))
    return s >= 3600 ? String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : String(format: "%d:%02d", s / 60, s % 60)
}

// the bar: it runs on its own while the film plays
private struct Bar: View {
    let s: TolgaRemoteAttributes.ContentState
    var body: some View {
        Group {
            if !s.paused && s.duration > 0 {
                ProgressView(timerInterval: s.startDate...s.startDate.addingTimeInterval(s.duration), countsDown: false) {
                    EmptyView()
                } currentValueLabel: {
                    EmptyView()
                }
            } else {
                ProgressView(value: s.duration > 0 ? s.now() / s.duration : 0)
            }
        }
        .progressViewStyle(.linear)
        .tint(teal)
    }
}

// where it is: counting on while it plays
private struct Elapsed: View {
    let s: TolgaRemoteAttributes.ContentState
    var body: some View {
        if s.paused {
            Text(clock(s.now()))
        } else {
            Text(timerInterval: s.startDate...Date.distantFuture, countsDown: false)
        }
    }
}

@available(iOS 17.0, *)
private struct Buttons: View {
    let s: TolgaRemoteAttributes.ContentState
    var size: CGFloat = 22
    var body: some View {
        HStack(spacing: size * 1.3) {
            Button(intent: TolgaSeekIntent(url: s.commandUrl, seconds: -10)) {
                Image(systemName: "gobackward.10").font(.system(size: size, weight: .semibold))
            }
            Button(intent: TolgaToggleIntent(url: s.commandUrl)) {
                Image(systemName: s.paused ? "play.fill" : "pause.fill")
                    .font(.system(size: size * 0.9, weight: .bold))
                    .foregroundStyle(tealInk)
                    .frame(width: size * 2.1, height: size * 2.1)
                    .background(Circle().fill(teal))
            }
            .accessibilityLabel(s.paused ? s.playLabel : s.pauseLabel)
            Button(intent: TolgaSeekIntent(url: s.commandUrl, seconds: 10)) {
                Image(systemName: "goforward.10").font(.system(size: size, weight: .semibold))
            }
        }
        .buttonStyle(.plain)
        .foregroundStyle(.white)
    }
}

@available(iOS 17.0, *)
struct TolgaRemoteLiveActivity: Widget {
    var body: some WidgetConfiguration {
        ActivityConfiguration(for: TolgaRemoteAttributes.self) { context in
            // ---- the lock screen
            let s = context.state
            VStack(alignment: .leading, spacing: 10) {
                HStack(alignment: .center, spacing: 12) {
                    Image(systemName: "laptopcomputer")
                        .font(.system(size: 20, weight: .semibold))
                        .foregroundStyle(teal)
                        .frame(width: 40, height: 40)
                        .background(RoundedRectangle(cornerRadius: 10).fill(teal.opacity(0.16)))
                    VStack(alignment: .leading, spacing: 2) {
                        Text(s.title).font(.system(size: 16, weight: .semibold)).lineLimit(1)
                        Text(s.subtitle).font(.system(size: 13)).foregroundStyle(.secondary).lineLimit(1)
                    }
                    Spacer(minLength: 8)
                    Buttons(s: s, size: 19)
                }
                Bar(s: s)
                HStack {
                    Elapsed(s: s).monospacedDigit()
                    Spacer()
                    if s.duration > 0 { Text(clock(s.duration)).monospacedDigit() }
                }
                .font(.system(size: 12))
                .foregroundStyle(.secondary)
            }
            .padding(16)
            .activityBackgroundTint(Color(white: 0.08))
            .activitySystemActionForegroundColor(teal)
            .foregroundStyle(.white)
        } dynamicIsland: { context in
            let s = context.state
            return DynamicIsland {
                DynamicIslandExpandedRegion(.leading) {
                    Image(systemName: "laptopcomputer")
                        .font(.system(size: 18, weight: .semibold))
                        .foregroundStyle(teal)
                        .padding(.leading, 4)
                }
                DynamicIslandExpandedRegion(.trailing) {
                    Elapsed(s: s)
                        .font(.system(size: 14))
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                        .frame(maxWidth: 70, alignment: .trailing)
                }
                DynamicIslandExpandedRegion(.center) {
                    VStack(spacing: 1) {
                        Text(s.title).font(.system(size: 15, weight: .semibold)).lineLimit(1)
                        Text(s.subtitle).font(.system(size: 12)).foregroundStyle(.secondary).lineLimit(1)
                    }
                }
                DynamicIslandExpandedRegion(.bottom) {
                    VStack(spacing: 10) {
                        Bar(s: s)
                        Buttons(s: s, size: 20)
                    }
                    .padding(.horizontal, 6)
                    .padding(.bottom, 4)
                }
            } compactLeading: {
                Image(systemName: "laptopcomputer").foregroundStyle(teal)
            } compactTrailing: {
                if s.paused {
                    Image(systemName: "pause.fill").foregroundStyle(.secondary)
                } else {
                    Elapsed(s: s).monospacedDigit().frame(maxWidth: 52).foregroundStyle(teal)
                }
            } minimal: {
                Image(systemName: s.paused ? "pause.fill" : "laptopcomputer").foregroundStyle(teal)
            }
            .keylineTint(teal)
        }
    }
}
