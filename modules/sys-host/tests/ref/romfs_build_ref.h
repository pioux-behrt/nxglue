// tests/ref/romfs_build_ref.h: the ports' RomFS image writer (romfs_build_ref.c). SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
bool romfs_build(const char *dir, const char *out, void (*progress)(uint64_t done, uint64_t total), char *why, size_t why_size);
uint64_t romfs_dir_bytes(const char *dir);
