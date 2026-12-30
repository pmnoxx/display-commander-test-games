#include "character.h"

#include <wincodec.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace DirectX;
using Microsoft::WRL::ComPtr;
using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;

namespace {

float Smooth(float from, float to, float x) {
    x = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// ---- the file ----

int Int(const JsonObject& object, const wchar_t* name, int otherwise = -1) {
    return static_cast<int>(object.GetNamedNumber(name, otherwise));
}

JsonObject Object(const JsonObject& object, const wchar_t* name) { return object.GetNamedObject(name, JsonObject()); }
JsonArray Array(const JsonObject& object, const wchar_t* name) { return object.GetNamedArray(name, JsonArray()); }

XMVECTOR Vector(const JsonObject& object, const wchar_t* name, FXMVECTOR otherwise) {
    const JsonArray numbers = Array(object, name);
    XMVECTOR v = otherwise;
    for (UINT i = 0; i < (std::min)(numbers.Size(), 4u); ++i) v = XMVectorSetByIndex(v, static_cast<float>(numbers.GetNumberAt(i)), i);
    return v;
}

// A glTF file in one piece (GLB): JSON, and after it the numbers and pictures that it refers to.
class File {
  public:
    File(const BYTE* data, size_t size) {
        const auto number = [&](uint64_t offset) {
            if (offset + 4 > size) throw std::runtime_error("the character file is cut off");
            UINT n = 0;
            memcpy(&n, data + offset, 4);
            return n;
        };
        const uint64_t json_size = number(0) == 0x46546C67 ? number(12) : 0;  // "glTF"
        if (json_size == 0) throw std::runtime_error("the character is not a VRM file");
        size_ = number(20 + json_size);
        if (20 + json_size + 8 + size_ > size) throw std::runtime_error("the character file is cut off");
        bytes_ = data + 20 + json_size + 8;
        json = JsonObject::Parse(winrt::to_hstring(std::string_view(reinterpret_cast<const char*>(data) + 20, static_cast<size_t>(json_size))));
    }

    JsonObject At(const wchar_t* list, int i) const { return json.GetNamedArray(list).GetObjectAt(i); }

    const BYTE* Bytes(uint64_t offset, uint64_t size) const {
        if (offset > size_ || size > size_ - offset) throw std::runtime_error("the character file is damaged");
        return bytes_ + offset;
    }

    // `width` numbers per element.
    std::vector<float> Numbers(int accessor, size_t width) const {
        const JsonObject a = At(L"accessors", accessor);
        const JsonObject view = At(L"bufferViews", Int(a, L"bufferView"));
        const int type = Int(a, L"componentType");
        const size_t size = type <= 5121 ? 1 : type <= 5123 ? 2 : 4;
        const size_t count = (std::max)(Int(a, L"count"), 0);
        const size_t stride = Int(view, L"byteStride", static_cast<int>(width * size));
        const BYTE* const start = Bytes(uint64_t{0} + Int(view, L"byteOffset", 0) + Int(a, L"byteOffset", 0),
                                        count == 0 ? 0 : uint64_t{count - 1} * stride + width * size);
        const float unit = !a.GetNamedBoolean(L"normalized", false) || size == 4 ? 1.0f : size == 2 ? 1.0f / 65535.0f : 1.0f / 255.0f;
        std::vector<float> numbers(count * width);
        for (size_t i = 0; i < numbers.size(); ++i) {
            const BYTE* const p = start + i / width * stride + i % width * size;
            numbers[i] = unit * (type == 5126 ? *reinterpret_cast<const float*>(p) : size == 4 ? static_cast<float>(*reinterpret_cast<const UINT*>(p))
                                 : size == 2 ? *reinterpret_cast<const USHORT*>(p) : *p);
        }
        return numbers;
    }

    JsonObject json;

  private:
    const BYTE* bytes_;
    uint64_t size_;
};

Character::Image Decode(IWICImagingFactory* factory, const BYTE* data, size_t size) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapSource> rgba;
    winrt::check_hresult(factory->CreateStream(&stream));
    winrt::check_hresult(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)));
    winrt::check_hresult(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    winrt::check_hresult(decoder->GetFrame(0, &frame));
    winrt::check_hresult(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame.Get(), &rgba));
    Character::Image image;
    winrt::check_hresult(rgba->GetSize(&image.width, &image.height));
    image.pixels.resize(size_t{4} * image.width * image.height);
    winrt::check_hresult(rgba->CopyPixels(nullptr, 4 * image.width, static_cast<UINT>(image.pixels.size()), image.pixels.data()));
    return image;
}

// ---- the skeleton ----

// Rotations are quaternions. Like all of DirectXMath, Then(a, b) is first a, then b.
XMVECTOR Then(FXMVECTOR first, FXMVECTOR second) { return XMQuaternionMultiply(first, second); }

XMVECTOR Arc(FXMVECTOR from, FXMVECTOR to) {  // the shortest way that turns `from` into `to`
    const XMVECTOR a = XMVector3Normalize(from);
    const XMVECTOR b = XMVector3Normalize(to);
    return XMQuaternionNormalize(XMVectorSetW(XMVector3Cross(a, b), 1.00001f + XMVectorGetX(XMVector3Dot(a, b))));
}

float Length(FXMVECTOR v) { return XMVectorGetX(XMVector3Length(v)); }

class Skeleton {
  public:
    explicit Skeleton(const File& file) {
        const JsonArray nodes = file.json.GetNamedArray(L"nodes");
        rest_.resize(nodes.Size());
        for (UINT i = 0; i < nodes.Size(); ++i) {
            const JsonObject node = nodes.GetObjectAt(i);
            rest_[i].translation = Vector(node, L"translation", XMVectorZero());
            rest_[i].rotation = Vector(node, L"rotation", XMQuaternionIdentity());
            rest_[i].scale = Vector(node, L"scale", XMVectorSplatOne());
            for (const auto& child : Array(node, L"children")) rest_[Known(static_cast<int>(child.GetNumber()))].parent = i;
        }
        for (const Node& node : rest_) {
            size_t depth = 0;
            for (int i = node.parent; i >= 0; i = rest_[i].parent) {
                if (++depth > rest_.size()) throw std::runtime_error("the character file is damaged");  // they go around in a circle
            }
        }
        now_ = rest_;
        for (size_t i = 0; i < rest_.size(); ++i) {
            rest_rotation_.push_back(Rotation(static_cast<int>(i)));
            rest_position_.push_back(Position(static_cast<int>(i)));
        }
        const JsonObject extensions = Object(file.json, L"extensions");
        for (const auto& bone : Object(Object(Object(extensions, L"VRMC_vrm"), L"humanoid"), L"humanBones")) {
            bones_[bone.Key().c_str()] = Known(Int(bone.Value().GetObject(), L"node"));
        }
        for (const wchar_t* bone : {L"hips", L"head", L"leftUpperArm", L"leftLowerArm", L"leftHand", L"leftUpperLeg", L"leftLowerLeg", L"leftFoot",
                                    L"rightUpperArm", L"rightLowerArm", L"rightHand", L"rightUpperLeg", L"rightLowerLeg", L"rightFoot"}) {
            if (Bone(bone) < 0) throw std::runtime_error("the character is not a VRM 1.0 file");
        }
        ReadConstraints(nodes);
        ReadSprings(Object(extensions, L"VRMC_springBone"));
    }

    int Bone(const std::wstring& name) const {  // -1: it has none
        const auto bone = bones_.find(name);
        return bone == bones_.end() ? -1 : bone->second;
    }

    int Known(int node) const {
        if (node < 0 || node >= static_cast<int>(rest_.size())) throw std::runtime_error("the character file is damaged");
        return node;
    }

    XMVECTOR RestPosition(int node) const { return rest_position_[node]; }

    XMMATRIX World(int node) const {
        XMMATRIX world = XMMatrixIdentity();
        for (; node >= 0; node = now_[node].parent) world *= now_[node].Matrix();
        return world;
    }
    XMVECTOR Position(int node) const { return World(node).r[3]; }
    XMVECTOR Rotation(int node) const {
        XMVECTOR rotation = XMQuaternionIdentity();
        for (; node >= 0; node = now_[node].parent) rotation = Then(rotation, now_[node].rotation);
        return rotation;
    }

    void Rest() { now_ = rest_; }

    // Turns a bone away from how it is at rest, whatever its parents do.
    void Turn(int node, FXMVECTOR turn) {
        if (node < 0) return;
        now_[node].rotation = Then(Then(rest_rotation_[node], turn), XMQuaternionInverse(Rotation(now_[node].parent)));
    }

    void Move(int node, FXMVECTOR position) {
        now_[node].translation = XMVector3Transform(position, XMMatrixInverse(nullptr, World(now_[node].parent)));
    }

    // Bends an arm or a leg so that its `end` gets to `target` and the joint between points to `bend`. `twist`: around itself, at the end.
    // `parent`: how the body part that it hangs on is turned. Returns how the end is turned.
    XMVECTOR Reach(int upper, int lower, int end, FXMVECTOR parent, FXMVECTOR target, FXMVECTOR bend, float twist) {
        const XMVECTOR upper_bone = rest_position_[lower] - rest_position_[upper];
        const XMVECTOR lower_bone = rest_position_[end] - rest_position_[lower];
        const float a = Length(upper_bone);
        const float b = Length(lower_bone);
        const XMVECTOR from = Position(upper);
        const XMVECTOR way = XMVector3Normalize(target - from);
        const float distance = std::clamp(Length(target - from), std::abs(a - b) + 0.01f, 0.999f * (a + b));
        const float along = (distance * distance + a * a - b * b) / (2.0f * distance);
        const XMVECTOR joint = along * way + std::sqrt((std::max)(a * a - along * along, 0.0f)) * XMVector3Normalize(bend - way * XMVector3Dot(bend, way));
        const XMVECTOR upper_turn = Then(parent, Arc(XMVector3Rotate(upper_bone, parent), joint));
        const XMVECTOR lower_turn = Then(upper_turn, Arc(XMVector3Rotate(lower_bone, upper_turn), distance * way - joint));
        Turn(upper, Then(XMQuaternionRotationAxis(upper_bone, 0.5f * twist), upper_turn));
        const XMVECTOR end_turn = Then(XMQuaternionRotationAxis(lower_bone, twist), lower_turn);
        Turn(lower, end_turn);
        return end_turn;
    }

    // Helper bones that follow others (VRMC_node_constraint): they keep the shoulders and hips in shape.
    void FollowConstraints() {
        for (const Constraint& c : constraints_) {
            Node& node = now_[c.node];
            const XMVECTOR rest = rest_[c.node].rotation;
            const XMVECTOR source_rest = rest_[c.source].rotation;
            const XMVECTOR source_turn = Then(now_[c.source].rotation, XMQuaternionInverse(source_rest));  // as its parent sees it
            XMVECTOR target;
            if (c.kind == L"aim") {
                const XMVECTOR parent = Rotation(node.parent);
                const XMVECTOR world = Then(rest, parent);
                const XMVECTOR arc = Arc(XMVector3Rotate(c.axis, world), Position(c.source) - Position(c.node));
                target = Then(Then(world, arc), XMQuaternionInverse(parent));
            } else if (c.kind == L"roll") {
                const XMVECTOR turn = Then(Then(rest, source_turn), XMQuaternionInverse(rest));  // as the node sees it
                target = Then(Then(turn, XMQuaternionInverse(Arc(c.axis, XMVector3Rotate(c.axis, turn)))), rest);
            } else {
                target = Then(Then(XMQuaternionInverse(source_rest), now_[c.source].rotation), rest);
            }
            node.rotation = XMQuaternionSlerp(rest, target, c.weight);
        }
    }

    // Hair and loose clothes (VRMC_springBone), one frame further. `body`: moves the whole character, as far as they feel it.
    void Swing(FXMMATRIX body, float seconds) {
        for (Spring& s : springs_) {
            const XMMATRIX parent = World(now_[s.node].parent) * body;
            const XMMATRIX rest = rest_[s.node].Matrix() * parent;  // where it would be without swinging
            const XMVECTOR head = rest.r[3];
            const XMVECTOR rest_tail = XMVector3Transform(s.tail, rest);
            const float length = Length(rest_tail - head);
            if (!s.started) s.now = s.before = rest_tail;
            s.started = true;
            const auto keep_length = [&](FXMVECTOR tail) { return head + length * XMVector3Normalize(tail - head); };
            XMVECTOR tail = keep_length(s.now + (1.0f - s.drag) * (s.now - s.before) + seconds * s.stiffness * XMVector3Normalize(rest_tail - head)
                                        + seconds * s.gravity);
            for (const Collider& c : s.colliders) {
                const XMMATRIX world = World(c.node) * body;
                const XMVECTOR a = XMVector3Transform(c.from, world);
                const XMVECTOR line = XMVector3Transform(c.to, world) - a;
                const float part = XMVectorGetX(XMVector3Dot(tail - a, line)) / (std::max)(XMVectorGetX(XMVector3LengthSq(line)), 1e-9f);
                const XMVECTOR away = tail - (a + std::clamp(part, 0.0f, 1.0f) * line);
                const float inside = c.radius + s.radius - Length(away);
                if (inside > 0.0f) tail = keep_length(tail + inside * XMVector3Normalize(away));
            }
            s.before = s.now;
            s.now = tail;
            now_[s.node].rotation = Then(Arc(s.tail, XMVector3Transform(tail, XMMatrixInverse(nullptr, rest))), rest_[s.node].rotation);
        }
    }

  private:
    struct Node {
        int parent = -1;
        XMVECTOR translation, rotation, scale;
        XMMATRIX Matrix() const { return XMMatrixAffineTransformation(scale, XMVectorZero(), rotation, translation); }
    };
    struct Constraint {
        std::wstring kind;
        int node, source;
        XMVECTOR axis;
        float weight;
    };
    struct Collider {  // a ball, or two and the space between them
        int node;
        XMVECTOR from, to;
        float radius;
    };
    struct Spring {
        int node;
        XMVECTOR tail;  // the next bone, as this one sees it
        XMVECTOR gravity;
        float stiffness, drag, radius;
        std::vector<Collider> colliders;
        XMVECTOR now, before;  // where the tail is
        bool started = false;
    };

    void ReadConstraints(const JsonArray& nodes) {
        for (UINT i = 0; i < nodes.Size(); ++i) {
            for (const auto& entry : Object(Object(Object(nodes.GetObjectAt(i), L"extensions"), L"VRMC_node_constraint"), L"constraint")) {
                const JsonObject c = entry.Value().GetObject();
                const std::wstring axis(c.GetNamedString(L"aimAxis", c.GetNamedString(L"rollAxis", L"X")));
                const float sign = axis.starts_with(L"Negative") ? -1.0f : 1.0f;
                constraints_.push_back({entry.Key().c_str(), static_cast<int>(i), Known(Int(c, L"source")),
                                        XMVectorSet(axis.back() == L'X' ? sign : 0.0f, axis.back() == L'Y' ? sign : 0.0f, axis.back() == L'Z' ? sign : 0.0f, 0.0f),
                                        static_cast<float>(c.GetNamedNumber(L"weight", 1.0))});
            }
        }
    }

    void ReadSprings(const JsonObject& extension) {
        const JsonArray colliders = Array(extension, L"colliders");
        const JsonArray groups = Array(extension, L"colliderGroups");
        for (const auto& value : Array(extension, L"springs")) {
            const JsonObject spring = value.GetObject();
            Spring s{};
            for (const auto& group : Array(spring, L"colliderGroups")) {
                for (const auto& i : Array(groups.GetObjectAt(static_cast<UINT>(group.GetNumber())), L"colliders")) {
                    const JsonObject collider = colliders.GetObjectAt(static_cast<UINT>(i.GetNumber()));
                    const JsonObject shapes = Object(collider, L"shape");
                    const JsonObject shape = shapes.HasKey(L"capsule") ? Object(shapes, L"capsule") : Object(shapes, L"sphere");
                    const XMVECTOR from = Vector(shape, L"offset", XMVectorZero());
                    s.colliders.push_back({Known(Int(collider, L"node")), from, Vector(shape, L"tail", from),
                                           static_cast<float>(shape.GetNamedNumber(L"radius", 0.0))});
                }
            }
            const JsonArray joints = Array(spring, L"joints");
            for (UINT i = 0; i + 1 < joints.Size(); ++i) {
                const JsonObject joint = joints.GetObjectAt(i);
                s.node = Known(Int(joint, L"node"));
                s.tail = rest_[Known(Int(joints.GetObjectAt(i + 1), L"node"))].translation;
                s.gravity = static_cast<float>(joint.GetNamedNumber(L"gravityPower", 0.0)) * Vector(joint, L"gravityDir", XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f));
                s.stiffness = static_cast<float>(joint.GetNamedNumber(L"stiffness", 1.0));
                s.drag = static_cast<float>(joint.GetNamedNumber(L"dragForce", 0.5));
                s.radius = static_cast<float>(joint.GetNamedNumber(L"hitRadius", 0.0));
                springs_.push_back(s);
            }
        }
    }

    std::vector<Node> rest_, now_;
    std::vector<XMVECTOR> rest_rotation_, rest_position_;
    std::map<std::wstring, int> bones_;
    std::vector<Constraint> constraints_;
    std::vector<Spring> springs_;
};

// ---- the movement ----

// First the character blows up a balloon. Then it holds on to it with both hands and is carried up, lets gas out to come down again, lets go
// of it and jumps for joy while the balloon flies around. The file looks along z and has its left at x.
class Player {
  public:
    Player(Skeleton* skeleton, FXMVECTOR mouth) : s_(*skeleton) {
        mouth_ = mouth - s_.RestPosition(s_.Bone(L"head"));
        const XMVECTOR shoulder = s_.RestPosition(s_.Bone(L"leftUpperArm"));
        arm_ = Length(s_.RestPosition(s_.Bone(L"leftLowerArm")) - shoulder)
               + Length(s_.RestPosition(s_.Bone(L"leftHand")) - s_.RestPosition(s_.Bone(L"leftLowerArm")));
        shoulder_height_ = XMVectorGetY(shoulder);
        grip_ = XMVectorSet(0.0f, shoulder_height_ + 0.95f * arm_ + 0.08f, 0.08f, 0.0f);
    }

    // Moves the skeleton to `time`, 0 to 1. `body` moves the whole character.
    Character::Balloon Pose(float time, XMMATRIX* body) {
        const float breaths = 5.0f * std::clamp(time / 0.35f, 0.0f, 1.0f);
        const float breath = std::sin(XM_2PI * breaths);
        const float raised = Smooth(0.35f, 0.42f, time) * (1.0f - Smooth(0.97f, 1.0f, time));  // the arms
        const float flying = Smooth(0.42f, 0.55f, time) * (1.0f - Smooth(0.62f, 0.8f, time));
        const float free = (std::max)(10.0f * time - 8.0f, 0.0f);  // seconds since the balloon was let go
        const float cheer = Smooth(0.0f, 0.25f, free) * (1.0f - Smooth(1.7f, 2.0f, free));
        const float hop = std::abs(std::sin(XM_2PI * free));
        const float landed = Smooth(0.77f, 0.8f, time) * (1.0f - Smooth(1.5f, 2.0f, free)) * std::pow(1.0f - hop, 4.0f);
        const float take_off = Smooth(0.35f, 0.4f, time) * (1.0f - Smooth(0.4f, 0.45f, time));
        const float swing = std::sin(XM_2PI * 14.0f * time);
        const float sway = std::sin(XM_2PI * 3.0f * time);
        const float height = 2.5f * flying + 0.3f * hop;

        // The balloon.
        const float air = (std::floor(breaths) + Smooth(0.0f, 0.6f, breaths - std::floor(breaths))) / 5.0f * (1.0f - 0.4f * Smooth(0.6f, 0.8f, time))
                          * (1.0f - Smooth(0.0f, 1.8f, free));
        const float size = 0.03f + 0.4f * std::sqrt(air);
        const auto flight = [](float t) { return t * XMVectorSet(std::sin(9.0f * t), 5.0f - 2.2f * t, std::sin(6.0f * t), 0.0f); };

        // The body.
        s_.Rest();
        const int hips = s_.Bone(L"hips");
        const float crouch = 0.015f + 0.01f * breath + 0.07f * take_off + 0.09f * landed;
        s_.Move(hips, s_.RestPosition(hips) + XMVectorSet(0.03f * sway * cheer, -crouch, -0.3f * crouch, 0.0f));
        const XMVECTOR hips_turn = XMQuaternionRotationRollPitchYaw(0.05f + 0.5f * crouch, 0.15f * sway * cheer, 0.05f * swing * flying);
        const XMVECTOR chest_turn = XMQuaternionRotationRollPitchYaw(0.06f + 0.09f * breath - 0.12f * raised + 1.5f * crouch, 0.2f * sway * cheer,
                                                                     -0.05f * swing * flying);
        s_.Turn(hips, hips_turn);
        s_.Turn(s_.Bone(L"spine"), XMQuaternionSlerp(hips_turn, chest_turn, 0.4f));
        s_.Turn(s_.Bone(L"chest"), XMQuaternionSlerp(hips_turn, chest_turn, s_.Bone(L"upperChest") < 0 ? 1.0f : 0.8f));
        s_.Turn(s_.Bone(L"upperChest"), chest_turn);

        // The head: looks at what it does, up at the balloon and after it.
        const int head = s_.Bone(L"head");
        XMFLOAT3 look;
        XMStoreFloat3(&look, XMVector3Normalize(grip_ + flight(free) - s_.Position(head) - XMVectorSet(0.0f, height, -0.4f, 0.0f)));
        const float after = Smooth(0.0f, 0.2f, free) * (1.0f - Smooth(1.6f, 2.0f, free));
        const float yaw = after * std::clamp(std::atan2(look.x, look.z), -1.0f, 1.0f) + 0.35f * flying * std::sin(XM_2PI * 4.0f * time);
        const float pitch = 0.05f + 0.12f * breath - after * std::clamp(std::asin(look.y), -0.2f, 0.6f) - 0.35f * raised * (1.0f - after) + 0.25f * flying;
        const XMVECTOR head_turn = XMQuaternionRotationRollPitchYaw(pitch, yaw, 0.08f * sway * cheer);
        s_.Turn(s_.Bone(L"neck"), XMQuaternionSlerp(chest_turn, head_turn, 0.5f));
        s_.Turn(head, head_turn);
        const XMVECTOR mouth = s_.Position(head) + XMVector3Rotate(mouth_, head_turn);
        const XMVECTOR hold = XMVectorLerp(mouth + XMVectorSet(0.0f, -0.005f, 0.03f, 0.0f), grip_, raised);

        for (const float side : {1.0f, -1.0f}) {
            const std::wstring name = side > 0.0f ? L"left" : L"right";
            const auto bone = [&](const wchar_t* part) { return s_.Bone(name + part); };

            const XMVECTOR shoulder_turn = Then(XMQuaternionRotationRollPitchYaw(0.0f, 0.0f, side * (0.3f * raised + 0.06f * (1.0f - breath) * (1.0f - raised))),
                                                chest_turn);
            s_.Turn(bone(L"Shoulder"), shoulder_turn);
            const float wave = std::sin(XM_2PI * 25.0f * time + (side > 0.0f ? 0.0f : 1.2f));
            const XMVECTOR holding = hold + XMVectorSet(side * std::lerp(0.07f, 0.035f, raised), -0.07f, -0.01f, 0.0f);
            const XMVECTOR cheering = XMVectorSet(side * (0.3f + 0.08f * wave), shoulder_height_ + (0.8f + 0.05f * wave) * arm_, 0.06f, 0.0f);
            const XMVECTOR hand_turn = s_.Reach(bone(L"UpperArm"), bone(L"LowerArm"), bone(L"Hand"), shoulder_turn, XMVectorLerp(holding, cheering, cheer),
                                                XMVectorSet(side, -1.0f + 0.9f * raised, 0.2f * raised, 0.0f), -side * (0.6f + 0.9f * cheer));
            s_.Turn(bone(L"Hand"), hand_turn);
            const float curl = 0.9f - 0.8f * cheer;
            for (const wchar_t* finger : {L"Index", L"Middle", L"Ring", L"Little"}) {
                float turned = 0.0f;
                for (const wchar_t* joint : {L"Proximal", L"Intermediate", L"Distal"}) {
                    turned -= side * curl;
                    s_.Turn(bone((std::wstring(finger) + joint).c_str()), Then(XMQuaternionRotationRollPitchYaw(0.0f, 0.0f, turned), hand_turn));
                }
            }

            // On the floor, or running in the air.
            const int foot = bone(L"Foot");
            const float leg = Length(s_.RestPosition(foot) - s_.RestPosition(bone(L"UpperLeg")));
            const float in_air = Smooth(0.0f, 0.3f, height);
            const XMVECTOR standing = s_.RestPosition(foot) + XMVectorSet(0.03f * side, 0.0f, 0.02f * side, 0.0f);
            const XMVECTOR hanging = s_.Position(bone(L"UpperLeg")) + XMVectorSet(0.0f, (-0.92f + 0.08f * side * swing * flying) * leg,
                                                                                (0.35f * side * swing * flying - 0.1f) * leg, 0.0f);
            const XMVECTOR foot_turn = s_.Reach(bone(L"UpperLeg"), bone(L"LowerLeg"), foot, hips_turn, XMVectorLerp(standing, hanging, in_air),
                                                XMVectorSet(0.15f * side, 0.0f, 1.0f, 0.0f), 0.0f);
            s_.Turn(foot, XMQuaternionSlerp(XMQuaternionRotationRollPitchYaw(0.0f, 0.1f * side, 0.0f),
                                            Then(XMQuaternionRotationRollPitchYaw(0.5f, 0.0f, 0.0f), foot_turn), in_air));
        }
        s_.FollowConstraints();

        // It hangs on the balloon and swings.
        *body = XMMatrixTranslationFromVector(-grip_)
                * XMMatrixRotationRollPitchYaw(0.12f * flying * std::sin(XM_2PI * 4.0f * time), 0.0f, 0.1f * flying * sway)
                * XMMatrixTranslationFromVector(grip_ + XMVectorSet(0.0f, height, 0.0f, 0.0f));

        XMVECTOR neck = XMVector3Transform(hold, *body);
        XMVECTOR way = XMVectorLerp(XMVectorSet(0.0f, 0.3f, 1.0f, 0.0f), XMVectorSet(-0.1f * flying * sway, 1.0f, 0.0f, 0.0f), raised);
        if (free > 0.0f) {
            neck = grip_ + flight(free);
            way = flight(free + 0.02f) - flight(free);
        }
        Character::Balloon balloon{.size = size, .height = height};
        const XMVECTOR to_right = XMVectorSet(-1.0f, 1.0f, 1.0f, 1.0f);
        XMStoreFloat3(&balloon.neck, to_right * neck);
        XMStoreFloat3(&balloon.top, to_right * (neck + (0.1f + 1.3f * size) * XMVector3Normalize(way)));
        return balloon;
    }

  private:
    Skeleton& s_;
    XMVECTOR mouth_, grip_;
    float arm_, shoulder_height_;
};

}  // namespace

Character LoadCharacter(const BYTE* data, size_t size) try {
    const File file(data, size);
    Skeleton skeleton(file);
    Character character;

    struct Bone {
        int node;
        XMMATRIX to_bone;
    };
    std::vector<Bone> bones;
    std::vector<UINT> first_bones;  // of each skin
    for (const auto& value : Array(file.json, L"skins")) {
        const JsonObject skin = value.GetObject();
        const JsonArray joints = skin.GetNamedArray(L"joints");
        const std::vector<float> matrices = file.Numbers(Int(skin, L"inverseBindMatrices"), 16);
        first_bones.push_back(static_cast<UINT>(bones.size()));
        for (UINT i = 0; i < joints.Size(); ++i) {
            bones.push_back({skeleton.Known(static_cast<int>(joints.GetNumberAt(i))), XMMATRIX(&matrices.at(16 * i + 15) - 15)});
        }
    }

    // The meshes, sorted by material.
    const JsonArray materials = Array(file.json, L"materials");
    std::vector<std::vector<UINT>> indices(materials.Size());
    const JsonArray nodes = file.json.GetNamedArray(L"nodes");
    std::map<std::pair<int, int>, UINT> first_vertices;
    for (UINT node = 0; node < nodes.Size(); ++node) {
        const int mesh = Int(nodes.GetObjectAt(node), L"mesh");
        const int skin = Int(nodes.GetObjectAt(node), L"skin");
        if (mesh < 0) continue;
        if (skin < 0) bones.push_back({static_cast<int>(node), XMMatrixIdentity()});
        const UINT first_bone = skin < 0 ? static_cast<UINT>(bones.size()) - 1 : first_bones.at(skin);
        for (const auto& value : file.At(L"meshes", mesh).GetNamedArray(L"primitives")) {
            const JsonObject primitive = value.GetObject();
            const JsonObject attributes = primitive.GetNamedObject(L"attributes");
            const int position = Int(attributes, L"POSITION");
            const auto [first, is_new] = first_vertices.try_emplace({position, node}, static_cast<UINT>(character.vertices.size()));
            if (is_new) {
                const std::vector<float> positions = file.Numbers(position, 3);
                const std::vector<float> normals = file.Numbers(Int(attributes, L"NORMAL"), 3);
                const std::vector<float> uvs = file.Numbers(Int(attributes, L"TEXCOORD_0"), 2);
                const std::vector<float> joints = skin < 0 ? std::vector<float>() : file.Numbers(Int(attributes, L"JOINTS_0"), 4);
                const std::vector<float> weights = skin < 0 ? std::vector<float>() : file.Numbers(Int(attributes, L"WEIGHTS_0"), 4);
                for (size_t i = 0; i < positions.size() / 3; ++i) {
                    Character::Vertex v{XMFLOAT3(&positions[3 * i]), XMFLOAT3(&normals.at(3 * i + 2) - 2), XMFLOAT2(&uvs.at(2 * i + 1) - 1),
                                        XMUINT4(first_bone, first_bone, first_bone, first_bone), XMFLOAT4(1.0f, 0.0f, 0.0f, 0.0f)};
                    if (skin >= 0) {
                        const float* const joint = &joints.at(4 * i + 3) - 3;
                        v.bones = XMUINT4(first_bone + static_cast<UINT>(joint[0]), first_bone + static_cast<UINT>(joint[1]),
                                          first_bone + static_cast<UINT>(joint[2]), first_bone + static_cast<UINT>(joint[3]));
                        v.weights = XMFLOAT4(&weights.at(4 * i + 3) - 3);
                    }
                    character.vertices.push_back(v);
                }
            }
            for (const float i : file.Numbers(Int(primitive, L"indices"), 1)) indices.at(Int(primitive, L"material")).push_back(first->second + static_cast<UINT>(i));
        }
    }
    for (const Character::Vertex& v : character.vertices) {
        if ((std::max)({v.bones.x, v.bones.y, v.bones.z, v.bones.w}) >= bones.size()) throw std::runtime_error("the character file is damaged");
    }

    std::map<int, int> images;  // image in the file -> in the character
    ComPtr<IWICImagingFactory> factory;  // without CoInitialize: C++/WinRT has started COM for the JSON
    winrt::check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    for (UINT i = 0; i < materials.Size(); ++i) {
        const JsonObject material = materials.GetObjectAt(i);
        const JsonObject pbr = Object(material, L"pbrMetallicRoughness");
        const JsonObject toon = Object(Object(material, L"extensions"), L"VRMC_materials_mtoon");
        const std::wstring name(material.GetNamedString(L"name", L""));
        const std::wstring alpha(material.GetNamedString(L"alphaMode", L"OPAQUE"));
        Character::Material m;
        m.first_index = static_cast<UINT>(character.indices.size());
        m.indices = static_cast<UINT>(indices[i].size());
        for (const UINT index : indices[i]) {
            if (index >= character.vertices.size()) throw std::runtime_error("the character file is damaged");
            character.indices.push_back(index);
        }
        const int texture = Int(Object(pbr, L"baseColorTexture"), L"index");
        if (texture >= 0) {
            const int source = Int(file.At(L"textures", texture), L"source");
            const auto [image, is_new] = images.try_emplace(source, static_cast<int>(character.images.size()));
            if (is_new) {
                const JsonObject view = file.At(L"bufferViews", Int(file.At(L"images", source), L"bufferView"));
                const size_t length = Int(view, L"byteLength");
                character.images.push_back(Decode(factory.Get(), file.Bytes(Int(view, L"byteOffset", 0), length), length));
            }
            m.image = image->second;
        } else {
            m.image = static_cast<int>(character.images.size());
            character.images.push_back({1, 1, {255, 255, 255, 255}});
        }
        m.outline = toon.GetNamedString(L"outlineWidthMode", L"none") != L"none";
        XMStoreFloat4(&m.constants.colour, Vector(pbr, L"baseColorFactor", XMVectorSplatOne()));
        XMStoreFloat3(&m.constants.shade, Vector(toon, L"shadeColorFactor", XMVectorReplicate(0.6f)));
        // shortcut: see-through materials are cut out where they are less than half there, sort and blend them if a character needs it.
        m.constants.cutoff = alpha == L"OPAQUE" ? 0.0f : static_cast<float>(material.GetNamedNumber(L"alphaCutoff", 0.5));
        // Every character gets its own colours; these are the names that VRoid Studio gives.
        m.constants.shirt = name.find(L"Tops") != std::wstring::npos ? 1.0f : 0.0f;
        m.constants.hair = name.find(L"Hair") != std::wstring::npos || name.find(L"Brow") != std::wstring::npos ? 1.0f : 0.0f;
        m.constants.bones = static_cast<UINT>(bones.size());
        character.materials.push_back(m);
    }

    // The lips: what is most in front on the lower half of the face.
    const XMVECTOR head = skeleton.RestPosition(skeleton.Bone(L"head"));
    const float eyes = XMVectorGetY(skeleton.Bone(L"leftEye") < 0 ? head + XMVectorReplicate(0.08f) : skeleton.RestPosition(skeleton.Bone(L"leftEye")));
    XMFLOAT3 mouth(0.0f, eyes - 0.06f, 0.0f);
    for (const Character::Vertex& v : character.vertices) {
        if (std::abs(v.position.x) < 0.015f && std::abs(v.position.y - mouth.y) < 0.012f) mouth.z = (std::max)(mouth.z, v.position.z);
    }

    // The hair needs some seconds to swing in: the first round is thrown away.
    Player player(&skeleton, XMLoadFloat3(&mouth));
    character.bones.resize(Character::kFrames * bones.size());
    character.balloons.resize(Character::kFrames);
    for (UINT i = 0; i < 2 * Character::kFrames; ++i) {
        const UINT frame = i % Character::kFrames;
        XMMATRIX body;
        const Character::Balloon& balloon = character.balloons[frame] = player.Pose(static_cast<float>(frame) / Character::kFrames, &body);
        // Less than half of the way up and down: the springs know no air, long hair would stand on end.
        skeleton.Swing(body * XMMatrixTranslation(0.0f, -0.65f * balloon.height, 0.0f), 10.0f / Character::kFrames);
        if (i < Character::kFrames) continue;
        std::vector<XMMATRIX> world(nodes.Size());
        for (UINT node = 0; node < nodes.Size(); ++node) world[node] = skeleton.World(node) * body * XMMatrixScaling(-1.0f, 1.0f, 1.0f);
        for (size_t bone = 0; bone < bones.size(); ++bone) {
            XMStoreFloat3x4(&character.bones[frame * bones.size() + bone], bones[bone].to_bone * world.at(bones[bone].node));
        }
    }
    return character;
} catch (const winrt::hresult_error& error) {
    throw std::runtime_error("cannot read the character: " + winrt::to_string(error.message()));
} catch (const std::out_of_range&) {
    throw std::runtime_error("the character file is damaged");
}
