// A character that plays with a balloon: the meshes and textures of a VRM 1.0 avatar, and how it moves.
#pragma once

#include <windows.h>

#include <DirectXMath.h>

#include <vector>

struct Character {
    static constexpr UINT kFrames = 600;  // ten seconds, then it starts again

    struct Vertex {
        DirectX::XMFLOAT3 position, normal;
        DirectX::XMFLOAT2 uv;
        DirectX::XMUINT4 bones;
        DirectX::XMFLOAT4 weights;
    };
    struct Image {
        UINT width = 0, height = 0;
        std::vector<BYTE> pixels;  // RGBA
    };
    struct Material {
        UINT first_index = 0, indices = 0;
        int image = 0;
        bool outline = false;
        // The constant buffer of scene.hlsl.
        struct Constants {
            DirectX::XMFLOAT4 colour{1.0f, 1.0f, 1.0f, 1.0f};
            DirectX::XMFLOAT3 shade{1.0f, 1.0f, 1.0f};
            float cutoff = 0.0f;
            float shirt = 0.0f, hair = 0.0f;
            UINT bones = 0;
            float unused = 0.0f;
        } constants;
    };
    struct Balloon {
        DirectX::XMFLOAT3 neck;
        float size;
        DirectX::XMFLOAT3 top;
        float height;  // of the character above the floor
    };

    std::vector<Vertex> vertices;
    std::vector<UINT> indices;
    std::vector<Material> materials;
    std::vector<Image> images;
    // For every frame, in meters from the place where the character stands: x to the right, y up, z forward.
    std::vector<DirectX::XMFLOAT3X4> bones;  // all of a frame, then the next frame
    std::vector<Balloon> balloons;
};

// Throws std::runtime_error if it is no VRM 1.0 file.
Character LoadCharacter(const BYTE* data, size_t size);
