// Raster PMTiles v3 reader for offline map packs made by tools/mappack.
// Same layout as src/core/tiles.cpp. Gzip via zlib, so the panel's LVGL decoder stays untouched.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class PmPack {
 public:
  std::function<bool(uint64_t off, uint32_t len, uint8_t *dst)> read;
  std::string name, error;
  int minZoom = 0, maxZoom = 0;
  uint8_t tileType = 0;  // 2 PNG, 3 JPEG
  bool open();
  bool get(int z, uint32_t x, uint32_t y, std::vector<uint8_t> &tile, std::string &mime);

 private:
  struct Entry {
    uint64_t id = 0, off = 0;
    uint32_t len = 0, run = 0;
  };
  bool readDir(uint64_t off, uint64_t len, std::vector<Entry> &d);
  static const Entry *find(const std::vector<Entry> &d, uint64_t id);
  static uint64_t tileId(int z, uint32_t x, uint32_t y);
  std::vector<Entry> root_;
  uint64_t leafOff_ = 0, dataOff_ = 0;
  uint8_t internalComp_ = 0, tileComp_ = 0;
};
