#pragma once

#include <stdint.h>
#include <stdio.h>

#include "FileSystem.h"

// The microSD slot of the senseBox MCU S2 (plan §4.7.1): own SPI bus (HSPI: CS 10, MOSI 11,
// SCK 12, MISO 13), so SD access never competes with the LoRa radio on the default SPI bus, and
// a power switch (SD_ENABLE, pin 9, LOW = on) used to fully reset a hung card.
//
// File access goes through the POSIX/VFS layer under /sd (fopen/fwrite/stat/readdir), which
// needs no String or File objects. The FAT volume itself is mounted by the Arduino SD library.

class SdCardFs : public FileSystem {
 public:
  // Files that can be open at the same time. Mounting takes one contiguous heap block of about
  // 4.2 KB plus 4.2 KB per file (4 KB sector buffers: FATFS_SECTOR_4096 + PER_FILE_CACHE).
  explicit SdCardFs(uint8_t maxOpenFiles = 2) : maxOpenFiles_(maxOpenFiles) {}

  bool mount() override;
  void unmount() override;
  bool ensureDir(const char* path) override;
  bool append(const char* path, const char* data, size_t len) override;
  int64_t fileSize(const char* path) override;
  int64_t read(const char* path, uint64_t offset, char* buf, size_t len) override;
  uint32_t fileMtime(const char* path) override;
  bool remove(const char* path) override;
  bool list(const char* dir, ListFn fn, void* ctx) override;
  bool space(uint64_t& totalBytes, uint64_t& freeBytes) override;
  void setTime(uint32_t utc) override;

  // Opens a file for sequential reading (e.g. a download), nullptr if that fails. The caller
  // closes it with fclose() before unmount().
  FILE* openRead(const char* path);

 private:
  uint8_t maxOpenFiles_;
  bool mounted_ = false;
};
