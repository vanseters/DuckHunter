// Imports the game files from the user's CD image (.iso, or .cue/.bin) on first launch.
#pragma once
#include <functional>
#include <string>

bool importCD(const std::string& imagePath, const std::string& dataDir, std::function<void(float)> progress,
              std::string& error);
bool cdImported(const std::string& dataDir);
void prepareDrives(const std::string& dataDir);
// First-run screen (welcome.cpp): asks for the CD image and imports it. False if the user quit.
bool runWelcome(const std::string& dataDir);
