#pragma once
// The viewers cmake/Encrypt.cmake compiles in (generated EncryptViewerBytes.cpp): the current
// src/encrypt/viewer.html and each src/encrypt/viewers/<sha256>.html. EncryptPage.cpp alone reads
// these; everything else goes through EncryptPage.h.
namespace putgd::encrypt {
struct CompiledViewer {const char* sha256;const unsigned char* bytes;unsigned long long size;};
extern const unsigned char encryptViewerBytes[];
extern const unsigned long long encryptViewerSize;
// Every file under src/encrypt/viewers/, ending in {nullptr,nullptr,0}.
extern const CompiledViewer encryptEarlierViewers[];
}
