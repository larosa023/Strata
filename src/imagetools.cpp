// Batch image tools. Each image is decoded with WIC (the codecs Windows has: HEIC needs the free
// "HEIF Image Extensions" from the Microsoft Store), turned upright by its EXIF orientation,
// scaled with the Fant filter, and written as a new file; the originals are never touched.
#include "imagetools.h"
#include <wincodec.h>
#include <atomic>
#include <thread>

static std::atomic<int> g_imgGen{0};

template <class T> static void Rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

static std::wstring Leaf(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

static std::wstring Stem(const std::wstring& name) {
    size_t d = name.find_last_of(L'.');
    return d == std::wstring::npos || d == 0 ? name : name.substr(0, d);
}

static unsigned long long FileBytes(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return 0;
    return ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static std::wstring FreeName(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext) {
    std::wstring p = dir + L"\\" + stem + ext;
    for (int n = 2; GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES && n < 10000; ++n)
        p = dir + L"\\" + stem + L" (" + std::to_wstring(n) + L")" + ext;
    return p;
}

static std::wstring HrText(HRESULT hr) {
    if (hr == WINCODEC_ERR_COMPONENTNOTFOUND)
        return L"Windows has no decoder for this kind of image (for HEIC photos, install \"HEIF Image Extensions\" from the Microsoft Store)";
    if (hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT || hr == WINCODEC_ERR_BADHEADER) return L"The file isn't an image Windows can read";
    if (hr == E_OUTOFMEMORY) return L"The image is too large";
    wchar_t buf[64];
    swprintf_s(buf, L"Error 0x%08X", (unsigned)hr);
    return buf;
}

// One image. Returns S_OK and the new file's path, or an error.
static HRESULT ConvertOne(IWICImagingFactory* wic, const ImageJob& job, const std::wstring& src, std::wstring& outPath) {
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* cur = nullptr;
    IWICBitmapFlipRotator* rot = nullptr;
    IWICBitmapScaler* sc = nullptr;
    IWICFormatConverter* cv = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fenc = nullptr;
    IPropertyBag2* props = nullptr;
    HRESULT hr = wic->CreateDecoderFromFilename(src.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frame);
    GUID srcFmt = GUID_ContainerFormatJpeg;
    if (SUCCEEDED(hr)) { dec->GetContainerFormat(&srcFmt); cur = frame; cur->AddRef(); }
    // upright by EXIF orientation (JPEG /app1, TIFF/HEIC /ifd)
    WICBitmapTransformOptions opt = WICBitmapTransformRotate0;
    if (SUCCEEDED(hr)) {
        IWICMetadataQueryReader* meta = nullptr;
        if (SUCCEEDED(frame->GetMetadataQueryReader(&meta)) && meta) {
            USHORT o = 1;
            PROPVARIANT pv;
            PropVariantInit(&pv);
            const wchar_t* keys[] = {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}", L"System.Photo.Orientation"};
            for (auto* k : keys) {
                if (SUCCEEDED(meta->GetMetadataByName(k, &pv)) && pv.vt == VT_UI2) { o = pv.uiVal; PropVariantClear(&pv); break; }
                PropVariantClear(&pv);
            }
            meta->Release();
            switch (o) {
                case 2: opt = WICBitmapTransformFlipHorizontal; break;
                case 3: opt = WICBitmapTransformRotate180; break;
                case 4: opt = WICBitmapTransformFlipVertical; break;
                case 6: opt = WICBitmapTransformRotate90; break;
                case 8: opt = WICBitmapTransformRotate270; break;
                default: break;
            }
        }
    }
    bool turned = opt == WICBitmapTransformRotate90 || opt == WICBitmapTransformRotate270;
    UINT w = 0, h = 0;
    if (SUCCEEDED(hr)) hr = cur->GetSize(&w, &h);
    if (SUCCEEDED(hr) && (w == 0 || h == 0)) hr = WINCODEC_ERR_BADIMAGE;
    if (SUCCEEDED(hr)) {
        UINT dw = turned ? h : w, dh = turned ? w : h;   // the size as it's shown
        UINT nw = dw, nh = dh;
        if (job.maxSide > 0) {
            UINT longSide = dw > dh ? dw : dh;
            if (longSide > (UINT)job.maxSide) {
                double f = (double)job.maxSide / longSide;
                nw = (UINT)(dw * f + 0.5); nh = (UINT)(dh * f + 0.5);
            }
        } else if (job.percent > 0 && job.percent != 100) {
            nw = (UINT)(dw * job.percent / 100.0 + 0.5); nh = (UINT)(dh * job.percent / 100.0 + 0.5);
        }
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        // scale first, straight from the decoder (it reads the file once, top to bottom), then turn:
        // turning first makes the decoder go through a JPEG again for every strip (a minute for a 12 MP photo)
        UINT sw = turned ? nh : nw, sh = turned ? nw : nh;
        if (sw != w || sh != h) {
            hr = wic->CreateBitmapScaler(&sc);
            if (SUCCEEDED(hr)) hr = sc->Initialize(cur, sw, sh, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) { cur->Release(); cur = sc; cur->AddRef(); }
        }
        if (SUCCEEDED(hr) && opt != WICBitmapTransformRotate0) {
            IWICBitmap* mem = nullptr;
            hr = wic->CreateBitmapFromSource(cur, WICBitmapCacheOnLoad, &mem);   // the (smaller) picture in memory
            if (SUCCEEDED(hr)) hr = wic->CreateBitmapFlipRotator(&rot);
            if (SUCCEEDED(hr)) hr = rot->Initialize(mem, opt);
            if (mem) mem->Release();
            if (SUCCEEDED(hr)) { cur->Release(); cur = rot; cur->AddRef(); }
        }
    }
    // output format: keep PNG/JPG/BMP/GIF/TIFF as they are unless asked; everything else becomes JPG
    bool png = job.format == 2 ||
               (job.format == 0 && (IsEqualGUID(srcFmt, GUID_ContainerFormatPng) || IsEqualGUID(srcFmt, GUID_ContainerFormatGif) ||
                                    IsEqualGUID(srcFmt, GUID_ContainerFormatBmp) || IsEqualGUID(srcFmt, GUID_ContainerFormatIco)));
    if (job.format == 0 && IsEqualGUID(srcFmt, GUID_ContainerFormatTiff)) png = true;
    if (SUCCEEDED(hr)) {
        hr = wic->CreateFormatConverter(&cv);
        if (SUCCEEDED(hr)) hr = cv->Initialize(cur, png ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR,
                                               WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr)) {
        outPath = FreeName(job.outDir, Stem(Leaf(src)), png ? L".png" : L".jpg");
        hr = wic->CreateStream(&stream);
        if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE);
        if (SUCCEEDED(hr)) hr = wic->CreateEncoder(png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, &enc);
        if (SUCCEEDED(hr)) hr = enc->Initialize(stream, WICBitmapEncoderNoCache);
        if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&fenc, &props);
        if (SUCCEEDED(hr) && !png && props) {
            PROPBAG2 opt{};
            opt.pstrName = (LPOLESTR)L"ImageQuality";
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_R4;
            v.fltVal = job.quality;
            props->Write(1, &opt, &v);
        }
        if (SUCCEEDED(hr)) hr = fenc->Initialize(props);
        UINT ow = 0, oh = 0;
        if (SUCCEEDED(hr)) hr = cv->GetSize(&ow, &oh);
        if (SUCCEEDED(hr)) hr = fenc->SetSize(ow, oh);
        WICPixelFormatGUID pf = png ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
        if (SUCCEEDED(hr)) hr = fenc->SetPixelFormat(&pf);
        if (SUCCEEDED(hr)) hr = fenc->WriteSource(cv, nullptr);
        if (SUCCEEDED(hr)) hr = fenc->Commit();
        if (SUCCEEDED(hr)) hr = enc->Commit();
    }
    Rel(props); Rel(fenc); Rel(enc); Rel(stream); Rel(cv); Rel(sc); Rel(rot); Rel(cur); Rel(frame); Rel(dec);
    if (FAILED(hr) && !outPath.empty()) DeleteFileW(outPath.c_str());   // no half-written files
    return hr;
}

void ImageJobCancel() { ++g_imgGen; }

bool ImageConvertFile(const ImageJob& job, const std::wstring& src, std::wstring& out, std::wstring& error) {
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* wic = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) {
        CreateDirectoryW(job.outDir.c_str(), nullptr);
        hr = ConvertOne(wic, job, src, out);
        wic->Release();
    }
    if (FAILED(hr)) error = HrText(hr);
    if (SUCCEEDED(co)) CoUninitialize();
    return SUCCEEDED(hr);
}

void ImageJobStart(HWND hwnd, ImageJob job) {
    int gen = ++g_imgGen;
    std::thread([hwnd, job, gen] {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IWICImagingFactory* wic = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        CreateDirectoryW(job.outDir.c_str(), nullptr);
        ImageProgress st;
        st.total = (int)job.files.size();
        st.outDir = job.outDir;
        DWORD lastPost = 0;
        for (auto& f : job.files) {
            if (gen != g_imgGen) break;
            std::wstring out;
            HRESULT hr = wic ? ConvertOne(wic, job, f, out) : E_FAIL;
            if (SUCCEEDED(hr)) { st.bytesIn += FileBytes(f); st.bytesOut += FileBytes(out); }
            else { ++st.failed; st.lastError = Leaf(f) + L": " + HrText(hr); }
            ++st.done;
            st.current = Leaf(f);
            if (GetTickCount() - lastPost > 150 && st.done < st.total) {
                lastPost = GetTickCount();
                PostMessageW(hwnd, WM_STRATA_IMAGES, 0, (LPARAM) new ImageProgress(st));
            }
        }
        st.finished = true;
        PostMessageW(hwnd, WM_STRATA_IMAGES, 0, (LPARAM) new ImageProgress(st));
        if (wic) wic->Release();
        if (SUCCEEDED(co)) CoUninitialize();
    }).detach();
}
