#include "GlyphPbfParser.h"
#include "DataLoaderResult.h"
#include "FontLoaderInterface.h"
#include "GraphicsObjectFactoryInterface.h"
#include "MutableTextureHolderInterface.h"
#include "FontProviderManager.h"
#include "TextHelper.h"
#include "TextureLoaderResult.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <protozero/pbf_writer.hpp>

#include <atomic>
#include <tuple>

namespace {
std::string glyphPbf(const std::vector<uint32_t> &codePoints) {
    std::string fontStackMessage;
    protozero::pbf_writer fontStackWriter{fontStackMessage};
    for (const auto codePoint : codePoints) {
        std::string glyphMessage;
        protozero::pbf_writer glyphWriter{glyphMessage};
        glyphWriter.add_uint32(1, codePoint);
        glyphWriter.add_bytes(2, std::string(49, static_cast<char>(192)));
        glyphWriter.add_uint32(3, 1);
        glyphWriter.add_uint32(4, 1);
        glyphWriter.add_sint32(5, -1);
        glyphWriter.add_sint32(6, 2);
        glyphWriter.add_uint32(7, 9);
        fontStackWriter.add_message(3, glyphMessage);
    }
    std::string document;
    protozero::pbf_writer documentWriter{document};
    documentWriter.add_message(1, fontStackMessage);
    return document;
}

std::string metricGlyphPbf(const std::vector<std::tuple<uint32_t, int32_t, uint32_t>> &glyphs) {
    std::string fontStackMessage;
    protozero::pbf_writer fontStackWriter{fontStackMessage};
    for (const auto &[codePoint, top, size] : glyphs) {
        std::string glyphMessage;
        protozero::pbf_writer glyphWriter{glyphMessage};
        glyphWriter.add_uint32(1, codePoint);
        if (size) glyphWriter.add_bytes(2, std::string((size + 6) * (size + 6), static_cast<char>(192)));
        glyphWriter.add_uint32(3, size);
        glyphWriter.add_uint32(4, size);
        glyphWriter.add_sint32(5, 0);
        glyphWriter.add_sint32(6, top);
        glyphWriter.add_uint32(7, 5);
        fontStackWriter.add_message(3, glyphMessage);
    }
    std::string document;
    protozero::pbf_writer documentWriter{document};
    documentWriter.add_message(1, fontStackMessage);
    return document;
}

std::string glyphPbf(uint32_t codePoint) {
    return glyphPbf(std::vector{codePoint});
}

class AsyncGlyphLoader final : public LoaderInterface {
public:
    TextureLoaderResult loadTexture(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        return {nullptr, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr};
    }

    DataLoaderResult loadData(const std::string &, const std::optional<std::string> &) override {
        ++synchronousLoads;
        return {std::nullopt, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr};
    }

    ::djinni::Future<TextureLoaderResult> loadTextureAsync(
            const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        return ::djinni::Promise<TextureLoaderResult>::resolve(
            TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr));
    }

    ::djinni::Future<DataLoaderResult> loadDataAsync(
            const std::string &url, const std::optional<std::string> &) override {
        ++asynchronousLoads;
        requestedUrl = url;
        return response.getFuture();
    }
    
    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }

    void cancel(const std::string &) override {}

    std::atomic<int> synchronousLoads = 0;
    std::atomic<int> asynchronousLoads = 0;
    std::string requestedUrl;
    ::djinni::Promise<DataLoaderResult> response;
};

class TestTextureHolder final : public TextureHolderInterface,
                                 public MutableTextureHolderInterface,
                                 public std::enable_shared_from_this<TestTextureHolder> {
public:
    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override { return 0; }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    ::djinni::DataRef getTextureRgbaBytes() override { return ::djinni::DataRef(std::vector<uint8_t>(4)); }
    void clearFromGraphics() override {}
    void uploadTextureRegion(const ::djinni::DataRef &, int32_t, int32_t, int32_t, int32_t) override {}
    std::shared_ptr<TextureHolderInterface> asTextureHolder() override { return shared_from_this(); }
};

class TestGraphicsFactory final : public GraphicsObjectFactoryInterface {
public:
    bool supportsTextureDecoding() override { return false; }
    std::shared_ptr<TextureHolderInterface> decodeTexture(const ::djinni::DataRef &, bool) override { return {}; }
    bool supportsHardwareTessellation() override { return false; }
    std::shared_ptr<MutableTextureHolderInterface> createMutableTextureHolder(const ::djinni::DataRef &, int32_t, int32_t) override {
        ++textures;
        return std::make_shared<TestTextureHolder>();
    }
    std::shared_ptr<Quad2dInterface> createQuad(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<TexturedPolygonInterface> createTexturedPolygon(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Quad2dInterface> createQuadTessellated(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Quad2dInterface> createQuadTessellatedDisplaced(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygon(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonTessellated(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<IcosahedronInterface> createIcosahedronObject(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<TriangleMeshInterface> createTriangleMesh(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<RenderTargetCompositeInterface> createRenderTargetComposite() override { return {}; }
    std::shared_ptr<Quad2dInstancedInterface> createQuadInstanced(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Quad2dStretchedInstancedInterface> createQuadStretchedInstanced(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<LineGroup2dInterface> createLineGroup(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<PolygonGroup2dInterface> createPolygonGroup(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<PolygonExtrusionPatternGroup2dInterface> createPolygonExtrusionPatternGroup(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<PolygonPatternGroup2dInterface> createPolygonPatternGroup(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<Quad2dInterface> createQuadMask(bool) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonMask(bool) override { return {}; }
    std::shared_ptr<Polygon2dInterface> createPolygonMaskTessellated(bool) override { return {}; }
    std::shared_ptr<TextInterface> createText(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }
    std::shared_ptr<TextInstancedInterface> createTextInstanced(const std::shared_ptr<ShaderProgramInterface> &) override { return {}; }

    int textures = 0;
};

class LocalFontLoader final : public FontLoaderInterface {
public:
    FontLoaderResult loadFont(const Font &font) override {
        ++loads;
        return {std::make_shared<TestTextureHolder>(),
                FontData(FontWrapper(font.name, 1, 1, Vec2D(1, 1), 24, 8), {}),
                LoaderStatus::OK};
    }

    int loads = 0;
};
}

TEST_CASE("SDF glyph-range PBF and UTF-8 code points") {
    std::string glyphMessage;
    protozero::pbf_writer glyphWriter{glyphMessage};
    glyphWriter.add_uint32(1, 65);
    glyphWriter.add_bytes(2, std::string(49, static_cast<char>(192)));
    glyphWriter.add_uint32(3, 1);
    glyphWriter.add_uint32(4, 1);
    glyphWriter.add_sint32(5, -1);
    glyphWriter.add_sint32(6, 2);
    glyphWriter.add_uint32(7, 9);

    std::string fontStackMessage;
    protozero::pbf_writer fontStackWriter{fontStackMessage};
    fontStackWriter.add_message(3, glyphMessage);
    std::string malformedGlyph;
    protozero::pbf_writer malformedWriter{malformedGlyph};
    malformedWriter.add_uint32(1, 66);
    malformedWriter.add_bytes(2, "too short");
    malformedWriter.add_uint32(3, 1);
    malformedWriter.add_uint32(4, 1);
    malformedWriter.add_sint32(5, 0);
    malformedWriter.add_sint32(6, 0);
    malformedWriter.add_uint32(7, 9);
    fontStackWriter.add_message(3, malformedGlyph);

    std::string document;
    protozero::pbf_writer documentWriter{document};
    documentWriter.add_message(1, fontStackMessage);

    const auto glyphs = GlyphPbfParser::parse(
        reinterpret_cast<const uint8_t *>(document.data()), document.size(), 0, 255);
    REQUIRE(glyphs.size() == 1);
    CHECK(glyphs[0].codePoint == 65);
    CHECK(glyphs[0].bitmap.size() == 49);
    CHECK(glyphs[0].left == -1);
    CHECK(glyphs[0].top == 2);
    CHECK(glyphs[0].advance == 9);

    const auto characters = TextHelper::splitUtf8("A\xE4\xB8\xAD\xF0\x9F\x98\x80");
    REQUIRE(characters.size() == 3);
    CHECK(characters[0].second == 0x41);
    CHECK(characters[1].second == 0x4E2D);
    CHECK(characters[2].second == 0x1F600);
}

TEST_CASE("SDF glyph ranges preload asynchronously") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto provider = std::make_shared<FontProviderManager>(
        nullptr, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);

    auto preload = provider->preloadFonts({{{"Test Font"}, "A"}});
    auto duplicate = provider->preloadFonts({{{"Test Font"}, "B"}});
    CHECK_FALSE(preload.isReady());
    CHECK_FALSE(duplicate.isReady());
    CHECK(loader->synchronousLoads == 0);
    CHECK(loader->asynchronousLoads == 1);
    CHECK(loader->requestedUrl == "https://example.test/Test%20Font/0-255.pbf");

    const auto document = glyphPbf(65);
    loader->response.setValue(DataLoaderResult(
        ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
        std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    preload.get();
    duplicate.get();

    auto cached = provider->preloadFonts({{{"Test Font"}, "A"}});
    CHECK(cached.isReady());
    cached.get();
    CHECK(loader->asynchronousLoads == 1);
}

TEST_CASE("SDF glyph atlases are shared with subset symbol groups") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto graphicsFactory = std::make_shared<TestGraphicsFactory>();
    auto provider = std::make_shared<FontProviderManager>(
        nullptr, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, graphicsFactory);

    auto preload = provider->preloadFonts({{{"Test Font"}, "AB"}});
    const auto document = glyphPbf(std::vector<uint32_t>{65, 66});
    loader->response.setValue(DataLoaderResult(
        ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
        std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    preload.get();

    const auto first = provider->loadFont({"Test Font"}, "AB");
    const auto reused = provider->loadFont({"Test Font"}, "A");

    REQUIRE(first->status == LoaderStatus::OK);
    CHECK(first->imageData == reused->imageData);
    CHECK(reused->fontData->glyphs.size() == 1);
    CHECK(graphicsFactory->textures == 1);
}

TEST_CASE("SDF glyph atlas cache evicts the least recently used page") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto graphicsFactory = std::make_shared<TestGraphicsFactory>();
    auto provider = std::make_shared<FontProviderManager>(
        nullptr, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, graphicsFactory);
    const auto document = glyphPbf(65);
    const auto loadNewFont = [&](const std::string &fontName) {
        loader->response = ::djinni::Promise<DataLoaderResult>();
        auto preload = provider->preloadFonts({{{fontName}, "A"}});
        loader->response.setValue(DataLoaderResult(
            ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
            std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
        preload.get();
        return provider->loadFont({fontName}, "A");
    };

    const auto firstA = loadNewFont("Font A");
    const auto firstB = loadNewFont("Font B");
    loadNewFont("Font C");
    loadNewFont("Font D");
    REQUIRE(graphicsFactory->textures == 4);

    CHECK(provider->loadFont({"Font A"}, "A")->imageData == firstA->imageData);
    loadNewFont("Font E");
    CHECK(graphicsFactory->textures == 5);

    CHECK(provider->loadFont({"Font A"}, "A")->imageData == firstA->imageData);
    const auto rebuiltB = provider->loadFont({"Font B"}, "A");
    CHECK(graphicsFactory->textures == 6);
    CHECK(rebuiltB->imageData != firstB->imageData);
    CHECK(firstB->imageData != nullptr);
}

TEST_CASE("Font loader takes priority over SDF glyph ranges") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto localFontLoader = std::make_shared<LocalFontLoader>();
    auto provider = std::make_shared<FontProviderManager>(
        localFontLoader, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);

    auto preload = provider->preloadFonts({{{"Test Font"}, "A"}});
    const auto document = glyphPbf(65);
    loader->response.setValue(DataLoaderResult(
        ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
        std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    preload.get();

    CHECK(provider->loadFont({"Test Font"}, "A")->status == LoaderStatus::OK);
    CHECK(localFontLoader->loads == 1);
}

TEST_CASE("Coalesced SDF glyph range failure reaches every waiter and can retry") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto localFontLoader = std::make_shared<LocalFontLoader>();
    auto provider = std::make_shared<FontProviderManager>(
        localFontLoader, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);

    auto first = provider->preloadFonts({{{"Test Font"}, "A"}});
    auto second = provider->preloadFonts({{{"Test Font"}, "B"}});
    REQUIRE(loader->asynchronousLoads == 1);

    loader->response.setValue(DataLoaderResult(
        std::nullopt, std::nullopt, LoaderStatus::ERROR_OTHER, std::nullopt, nullptr));
    first.get();
    second.get();
    CHECK_FALSE(provider->hasGlyphRanges({{{"Test Font"}, "A"}}));
    CHECK(provider->loadFont({"Test Font"}, "A")->status == LoaderStatus::OK);
    CHECK(localFontLoader->loads == 1);

    loader->response = ::djinni::Promise<DataLoaderResult>();
    auto retry = provider->preloadFonts({{{"Test Font"}, "A"}});
    CHECK(loader->asynchronousLoads == 2);
    const auto document = glyphPbf(65);
    loader->response.setValue(DataLoaderResult(
        ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
        std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    retry.get();
    CHECK(provider->hasGlyphRanges({{{"Test Font"}, "A"}}));
    CHECK_FALSE(provider->hasGlyphRanges({{{"Test Font"}, "A\xC4\x80"}})); // A second, unloaded Unicode range.
}

TEST_CASE("SDF glyph metrics stay relative to the font ascender") {
    auto loader = std::make_shared<AsyncGlyphLoader>();
    auto graphicsFactory = std::make_shared<TestGraphicsFactory>();
    auto provider = std::make_shared<FontProviderManager>(
        nullptr, "https://example.test/{fontstack}/{range}.pbf",
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, graphicsFactory);

    auto preload = provider->preloadFonts({{{"Test Font"}, " A"}});
    // A space carries no bitmap, so its top is the negated ascender; "A" sits 4px below it.
    const auto document = metricGlyphPbf({{32, -22, 0}, {65, -4, 1}});
    loader->response.setValue(DataLoaderResult(
        ::djinni::DataRef(std::vector<uint8_t>(document.begin(), document.end())),
        std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    preload.get();

    const auto result = provider->loadFont({"Test Font"}, " A");
    REQUIRE(result->status == LoaderStatus::OK);
    CHECK(result->fontData->info.base == Catch::Approx(22.0 / 24.0));
    CHECK(result->fontData->info.lineHeight > result->fontData->info.base);

    const FontGlyph *space = nullptr;
    const FontGlyph *letter = nullptr;
    for (const auto &glyph : result->fontData->glyphs) {
        if (glyph.charCode == " ") space = &glyph;
        if (glyph.charCode == "A") letter = &glyph;
    }
    REQUIRE(space);
    REQUIRE(letter);
    // The bitmap top sits one border above the glyph top, measured down from the ascender line.
    CHECK(letter->bearing.y == Catch::Approx((-4.0 + 3.0) / 24.0));
    CHECK(letter->advance.x == Catch::Approx(5.0 / 24.0));
    CHECK(space->advance.x == Catch::Approx(5.0 / 24.0));
    CHECK(space->boundingBoxSize.x == 0.0);
    CHECK(space->boundingBoxSize.y == 0.0);
}

TEST_CASE("Inkless SDF glyphs survive either bitmap convention") {
    const auto parse = [](bool borderOnlyBitmap) {
        std::string glyphMessage;
        protozero::pbf_writer glyphWriter{glyphMessage};
        glyphWriter.add_uint32(1, 32);
        if (borderOnlyBitmap) {
            glyphWriter.add_bytes(2, std::string(6 * 6, static_cast<char>(0)));
        }
        glyphWriter.add_uint32(3, 0);
        glyphWriter.add_uint32(4, 0);
        glyphWriter.add_sint32(5, 0);
        glyphWriter.add_sint32(6, -22);
        glyphWriter.add_uint32(7, 5);

        std::string fontStackMessage;
        protozero::pbf_writer fontStackWriter{fontStackMessage};
        fontStackWriter.add_message(3, glyphMessage);
        std::string document;
        protozero::pbf_writer documentWriter{document};
        documentWriter.add_message(1, fontStackMessage);
        return GlyphPbfParser::parse(
            reinterpret_cast<const uint8_t *>(document.data()), document.size(), 0, 255);
    };

    for (const bool borderOnlyBitmap : {false, true}) {
        const auto glyphs = parse(borderOnlyBitmap);
        REQUIRE(glyphs.size() == 1);
        CHECK(glyphs[0].codePoint == 32);
        CHECK(glyphs[0].advance == 5);
        // A border-only bitmap holds no ink, so it must not reach the atlas.
        CHECK(glyphs[0].bitmap.empty());
    }
}
