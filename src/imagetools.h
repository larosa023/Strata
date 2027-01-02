#pragma once
// Batch image tools: resize, convert and shrink photos (WIC, on a background thread).
#include "common.h"
#include <string>
#include <vector>

struct ImageJob {
    std::vector<std::wstring> files;
    std::wstring outDir;      // where the new images go (made if missing)
    int maxSide = 0;          // longest side in pixels; 0 = keep size
    int percent = 100;        // used when maxSide == 0
    int format = 0;           // 0 = keep (HEIC/WebP etc. become JPG), 1 = JPG, 2 = PNG
    float quality = 0.85f;    // JPG quality
};

struct ImageProgress {
    int done = 0, total = 0, failed = 0;
    bool finished = false;
    unsigned long long bytesIn = 0, bytesOut = 0;
    std::wstring outDir, lastError, current;
};

bool IsImageFile(const std::wstring& path);      // preview.cpp: by extension (jpg png heic webp ...)
void ImageJobStart(HWND hwnd, ImageJob job);    // posts WM_STRATA_IMAGES with ImageProgress* (caller deletes)
void ImageJobCancel();
// One image, now, on the calling thread (the self-check uses it).
bool ImageConvertFile(const ImageJob& job, const std::wstring& src, std::wstring& out, std::wstring& error);
