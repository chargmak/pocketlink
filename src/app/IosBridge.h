// iPhone-only helpers that need UIKit (Objective-C++, see IosBridge.mm).
#pragma once

#include <string>

namespace pl::ios {

// Opens the Files picker; `done` gets a readable copy of the chosen file
// (or is never called if the player cancels). Runs on the main thread.
void pickFile(void (*done)(void* userdata, const char* path), void* userdata);

// The app's Documents folder (shown in the Files app as "PocketLink").
std::string documentsDir();

// Opens SideStore, which installs PocketLink updates on iPhone.
void openSideStore();

}  // namespace pl::ios
