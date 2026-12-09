#include "BlockTextures.h"
#include "Paths.h"

#include <stb/stb_image.h>

#include <cmath>
#include <stdexcept>
#include <string>

std::vector<BlockTexTexels> loadBlockTextureTexels() {
    constexpr glm::vec3 kReferenceTint{145.0f, 189.0f, 89.0f};  // the colour the side's greens were made with
    auto toLinear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };

    std::vector<BlockTexTexels> layers;
    for (const BlockTexFile& file : kBlockTexFiles) {
        const std::string path = paths::textureDir() + "blocks64/" + file.name + ".png";
        int w = 0, h = 0, channels = 0;
        stbi_uc* pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);
        if (!pixels) throw std::runtime_error("Failed to load " + path + ": " + stbi_failure_reason());
        if (w != kBlockTexSize || h != kBlockTexSize) {
            stbi_image_free(pixels);
            throw std::runtime_error(path + ": block textures must be " + std::to_string(kBlockTexSize) + "x" + std::to_string(kBlockTexSize));
        }
        BlockTexTexels& texels = layers.emplace_back();
        for (int i = 0; i < kBlockTexSize * kBlockTexSize; ++i) {
            glm::vec3 srgb = glm::vec3(pixels[i * 4], pixels[i * 4 + 1], pixels[i * 4 + 2]);
            float mask = 0.0f;
            if (file.tint == BlockTexFile::Tint::All) {
                mask = 1.0f;
            } else if (file.tint == BlockTexFile::Tint::Emissive) {
                mask = (srgb.r > 230.0f && srgb.g > 140.0f) ? 1.0f : 0.0f;
            } else if (file.tint == BlockTexFile::Tint::Green && srgb.g > srgb.r + 16.0f && srgb.g > srgb.b + 16.0f) {
                const glm::vec3 ratio = srgb / kReferenceTint;
                srgb = glm::vec3(std::min((ratio.r + ratio.g + ratio.b) / 3.0f, 1.0f) * 255.0f);
                mask = 1.0f;
            }
            if (file.tint == BlockTexFile::Tint::Cutout) mask = pixels[i * 4 + 3] >= 128 ? 1.0f : 0.0f;
            texels[i] = {toLinear(srgb.r / 255.0f), toLinear(srgb.g / 255.0f), toLinear(srgb.b / 255.0f), mask};
        }
        stbi_image_free(pixels);
        if (file.tint == BlockTexFile::Tint::Cutout) {
            // Transparent texels take the mean opaque colour, so filtering never pulls in black at the edges.
            glm::vec3 sum(0.0f);
            float count = 0.0f;
            for (const glm::vec4& t : texels)
                if (t.a > 0.5f) sum += glm::vec3(t), count += 1.0f;
            const glm::vec3 fill = count > 0.0f ? sum / count : glm::vec3(0.0f);
            for (glm::vec4& t : texels)
                if (t.a <= 0.5f) t = glm::vec4(fill, 0.0f);
        }
    }
    return layers;
}

const std::vector<glm::vec4>& blockTextureMeans() {
    static const std::vector<glm::vec4> means = [] {
        std::vector<glm::vec4> out;
        for (const BlockTexTexels& texels : loadBlockTextureTexels()) {
            glm::vec4 sum(0.0f);
            for (const glm::vec4& t : texels) sum += t;
            out.push_back(sum / static_cast<float>(texels.size()));
        }
        return out;
    }();
    return means;
}
