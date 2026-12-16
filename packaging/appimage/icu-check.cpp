// ICU-23572: closing either converter must leave the other usable.
// ucnv_setSubstString also makes and closes an internal clone.
#include <unicode/ucnv.h>
#include <memory>

using Converter = std::unique_ptr<UConverter, decltype(&ucnv_close)>;

static bool check(bool closeOriginal)
{
    UErrorCode status = U_ZERO_ERROR;
    Converter original(ucnv_open("x11-compound-text", &status), ucnv_close);
    if (U_FAILURE(status) || !original)
        return false;
    Converter copy(ucnv_clone(original.get(), &status), ucnv_close);
    if (U_FAILURE(status) || !copy)
        return false;
    (closeOriginal ? original : copy).reset();
    auto *remaining = (closeOriginal ? copy : original).get();
    ucnv_setSubstString(remaining, u"?", 1, &status);
    // Thai needs a subconverter. It must stay referenced even after eviction
    // of unused converters from the shared cache.
    ucnv_flushCache();
    constexpr UChar thai[] = u"\u0e01\u0e02";
    char encoded[16]{};
    const auto bytes = ucnv_fromUChars(remaining, encoded, 16, thai, 2, &status);
    if (U_FAILURE(status))
        return false;
    UChar result[8]{};
    const auto length = ucnv_toUChars(remaining, result, 8, encoded, bytes, &status);
    return U_SUCCESS(status) && length == 2 && result[0] == thai[0] && result[1] == thai[1];
}

int main()
{
    return check(true) && check(false) ? 0 : 1;
}
