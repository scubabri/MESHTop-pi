#pragma once
#include <string>

namespace app {

struct Options {
  std::string dataDir;
  std::string webRoot;
  std::string listen;  // empty: use the settings file
  int port = -1;       // -1: use the settings file
  bool demo = false;   // force demo mode for this process
};

int run(const Options &opt);
void requestStop();
int boundPort();

}  // namespace app
