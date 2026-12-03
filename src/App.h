#pragma once

// The whole player: window, playback, casting and the UI event loop. main() just constructs
// one and calls run(). Its state still lives as locals inside run() for now; later phases
// promote that state to members and split run() into smaller methods.
struct App {
    int run(int argc, char** argv);
};
