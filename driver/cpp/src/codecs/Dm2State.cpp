// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "codecs/Dm2State.h"

#include "codecs/Dm2Demo.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <map>
#include <optional>
#include <vector>

namespace Dud
{
namespace
{
constexpr std::size_t MaxPacket = 1024 * 1024;
constexpr std::size_t MaxText = 48 * 1024 * 1024; // of each output
constexpr int MaxEntities = 1024;
constexpr int FirstModel = 32, FirstSound = 672; // configuration strings
constexpr float ShortAngle = 360.0F / 65536, ByteAngle = 360.0F / 256;

using Vector = std::array<float, 3>;

struct Damaged // the packet cannot be read any further
{
};

class Message
{
  public:
    explicit Message(std::span<const std::byte> bytes) : _bytes(bytes)
    {
    }
    [[nodiscard]] auto AtEnd() const -> bool
    {
        return _at == _bytes.size();
    }
    void Skip(std::size_t count)
    {
        Need(count);
        _at += count;
    }
    auto Byte() -> std::uint32_t
    {
        Need(1);
        return std::to_integer<std::uint32_t>(_bytes[_at++]);
    }
    auto Char() -> std::int32_t
    {
        return static_cast<std::int8_t>(Byte());
    }
    auto Word() -> std::uint32_t
    {
        const auto low = Byte();
        return low | Byte() << 8;
    }
    auto Short() -> std::int32_t
    {
        return static_cast<std::int16_t>(Word());
    }
    auto Long() -> std::uint32_t
    {
        const auto low = Word();
        return low | Word() << 16;
    }
    auto Float() -> float
    {
        return std::bit_cast<float>(Long());
    }
    auto Position() -> Vector
    {
        Vector out;
        for (auto &v : out)
            v = static_cast<float>(Short()) * 0.125F;
        return out;
    }
    auto Chars(float scale) -> Vector
    {
        Vector out;
        for (auto &v : out)
            v = static_cast<float>(Char()) * scale;
        return out;
    }
    auto Angles() -> Vector
    {
        Vector out;
        for (auto &v : out)
            v = static_cast<float>(Short()) * ShortAngle;
        return out;
    }
    auto Fraction() -> float
    {
        return static_cast<float>(Byte()) / 255.0F;
    }
    auto Text() -> std::string_view
    {
        const auto rest = _bytes.subspan(_at);
        const auto end = std::ranges::find(rest, std::byte{0});
        if (end == rest.end())
            throw Damaged{};
        const auto length = static_cast<std::size_t>(end - rest.begin());
        _at += length + 1;
        return {reinterpret_cast<const char *>(rest.data()), length};
    }
    auto Raw(std::size_t count) -> std::span<const std::byte>
    {
        Need(count);
        const auto out = _bytes.subspan(_at, count);
        _at += count;
        return out;
    }

  private:
    void Need(std::size_t count) const
    {
        if (count > _bytes.size() - _at)
            throw Damaged{};
    }
    std::span<const std::byte> _bytes;
    std::size_t _at = 0;
};

struct Entity
{
    Vector Origin{}, Angles{}, OldOrigin{}, Color{}, AttachAngles{};
    std::uint32_t Model = 0, Model2 = 0;
    std::uint32_t Frame = 0, Animation = 0;
    float Scale = 1, Alpha = 1;
    std::int32_t Radius = 0, Parent = 0;
    std::uint32_t Tag = 0, TagExtra = 0; // the 4 high bits and the 12 low bits of the word of the attachment
    std::vector<std::uint8_t> Groups;
    std::uint32_t FieldD0 = 0, FieldD4 = 0;
    std::int32_t FieldDc = 0; // no value in the demos of the game tells what these three are
    std::uint32_t Skin = 0, Effects = 0, Solid = 0;
    std::int32_t RenderFx = 64, Sound = 0;

    auto operator==(const Entity &) const -> bool = default;
};

struct Player
{
    std::uint32_t Type = 0, Time = 0, Flags = 0, GravityAxes = 0, Mood = 0, FallbackMood = 0, Fov = 0, RenderFlags = 0;
    std::int32_t Gravity = 0;
    Vector Origin{}, Velocity{}, DeltaAngles{}, ViewOffset{}, ViewAngles{}, KickAngles{}, GunAngles{}, GunOffset{};
    std::array<float, 4> Blend{};
    std::array<std::int32_t, 32> Stats{};
};

struct Frame
{
    std::int32_t Number = 0;
    Player State;
    std::map<int, Entity> Entities;
};

void Append(std::string &out, float value)
{
    if (!(value > -1e30F && value < 1e30F)) // no such numbers in JSON
        value = 0;
    std::array<char, 48> text;
    const auto result = std::to_chars(text.data(), text.data() + text.size(), value + 0.0F); // no "-0"
    out.append(text.data(), result.ptr);
}
void Append(std::string &out, std::int32_t value)
{
    out += std::to_string(value);
}
void Append(std::string &out, std::uint32_t value)
{
    out += std::to_string(value);
}

/// The columns of a CSV row
class Row
{
  public:
    explicit Row(std::string &out) : _out(out)
    {
    }
    template <typename T> auto operator<<(const T &value) -> Row &
    {
        Next();
        Append(_out, value);
        return *this;
    }
    template <typename T, std::size_t N> auto operator<<(const std::array<T, N> &values) -> Row &
    {
        for (const auto v : values)
            *this << v;
        return *this;
    }
    auto Text(std::string_view text) -> Row &
    {
        Next();
        if (text.empty())
            return *this;
        _out += '"';
        for (const char c : text)
        {
            const auto u = static_cast<unsigned char>(c);
            if (c == '"')
                _out += "\"\"";
            else if (u < 32)
                _out += ' ';
            else if (u < 128)
                _out += c;
            else // Windows-1252 letters are the ones of Latin-1
                (_out += static_cast<char>(0xC0 | u >> 6)) += static_cast<char>(0x80 | (u & 63));
        }
        _out += '"';
        return *this;
    }

  private:
    void Next()
    {
        if (!_first)
            _out += ',';
        _first = false;
    }
    std::string &_out;
    bool _first = true;
};

class Decoder
{
  public:
    auto Run(std::span<const std::byte> bytes) -> Dm2State
    {
        _out.Player = "frame,movement,x,y,z,velocityX,velocityY,velocityZ,pitch,yaw,roll,viewX,viewY,viewZ,kickPitch,kickYaw,kickRoll,"
                      "deltaPitch,deltaYaw,deltaRoll,gunPitch,gunYaw,gunRoll,gunX,gunY,gunZ,blendR,blendG,blendB,blendA,fov,renderFlags,"
                      "movementFlags,movementTime,gravity,gravityAxes,musicMood,musicFallback";
        for (int i = 0; i < 32; ++i)
            _out.Player += ",stat" + std::to_string(i);
        _out.Player += '\n';
        _out.Entities = "frame,entity,change,model,x,y,z,pitch,yaw,roll,animation,animationFrame,previousFrame,scale,alpha,red,green,blue,radius,"
                        "parent,parentTag,parentTagExtra,parentPitch,parentYaw,parentRoll,model2,skin,effects,renderFx,solid,sound,soundFlags,"
                        "groups,oldX,oldY,oldZ,fieldD0,fieldD4,fieldDC\n";
        std::size_t packets = 0, damaged = 0;
        while (bytes.size() >= 4)
        {
            Message length(bytes.first(4));
            const auto size = length.Long();
            bytes = bytes.subspan(4);
            if (size == 0 || size > MaxPacket || size > bytes.size())
                break;
            Message packet(bytes.first(size));
            bytes = bytes.subspan(size);
            ++packets;
            try
            {
                while (!packet.AtEnd())
                    Read(packet);
            }
            catch (const Damaged &)
            {
                ++damaged;
                if (_open) // the event that was being written
                {
                    _events.resize(_eventStart);
                    --_eventCount;
                    _open = false;
                }
            }
        }
        _out.Events = "{\n  \"events\": [" + _events + "\n  ]\n}\n";
        _out.Summary = "{\"packets\":" + std::to_string(packets) + ",\"packetsNotFullyDecoded\":" + std::to_string(damaged) +
                       ",\"frames\":" + std::to_string(_frameCount) + ",\"baselines\":" + std::to_string(_baselineCount) +
                       ",\"entityRows\":" + std::to_string(_rows) + ",\"events\":" + std::to_string(_eventCount) +
                       ",\"outputTruncated\":" + (_truncated ? "true" : "false") + '}';
        return std::move(_out);
    }

  private:
    void Read(Message &m)
    {
        switch (const auto op = m.Byte(); op)
        {
        case 3:
            Effect(m);
            break;
        case 4:
            TextEvent("layout", m.Text());
            break;
        case 5:
            Inventory(m);
            break;
        case 6:
            TextEvent("consoleCommand", m.Text());
            break;
        case 7:
            break;
        case 11: {
            const auto level = m.Byte();
            Begin("print");
            Number("level", level);
            String("text", m.Text());
            End();
            break;
        }
        case 12:
            TextEvent("command", m.Text());
            break;
        case 10:
            Sound(m);
            break;
        case 13: // the server data: in the report of Dm2Demo
            m.Skip(9);
            m.Text();
            m.Skip(2);
            m.Text();
            break;
        case 14: {
            const auto key = static_cast<int>(m.Short());
            const auto text = m.Text();
            if (key >= 0 && key < 4096)
                _strings[key] = text;
            if (_current && _strings.size() <= 4096)
            {
                Begin("configString");
                Number("key", key);
                String("text", text);
                End();
            }
            break;
        }
        case 15: {
            const auto [bits, number] = EntityHeader(m);
            _baselines[number] = Delta(m, {}, bits).first;
            ++_baselineCount;
            break;
        }
        case 16:
            TextEvent("centerPrint", m.Text());
            break;
        case 21:
            ReadFrame(m);
            break;
        case 24:
            Console(m, m.Short());
            break;
        case 25:
            Surfaces(m, true);
            break;
        default: // disconnect, reconnect and download are not in recordings
            throw Damaged{};
        }
    }

    // ---- entities

    static auto EntityHeader(Message &m) -> std::pair<std::uint32_t, int>
    {
        auto bits = m.Byte();
        for (const int shift : {8, 16, 24})
        {
            if (!(bits & 0x80U << (shift - 8)))
                break;
            bits |= m.Byte() << shift;
        }
        const auto number = bits & 0x100 ? m.Short() : static_cast<std::int32_t>(m.Byte());
        if (number < 0 || number >= MaxEntities)
            throw Damaged{};
        return {bits, number};
    }

    /// The new state and the frame to animate from (-1: not given)
    static auto Delta(Message &m, Entity e, std::uint32_t bits) -> std::pair<Entity, std::int32_t>
    {
        std::int32_t previous = -1;
        if (bits & 0x800)
            e.Model = (e.Model & 0xFF00) | m.Byte();
        if (bits & 0x100000)
            e.Model2 = (e.Model2 & 0xFF00) | m.Byte();
        if (bits & 0x200000)
            e.Model = (e.Model & 0xFF) | m.Byte() << 8;
        if (bits & 0x400000)
            e.Model2 = (e.Model2 & 0xFF) | m.Byte() << 8;
        if (bits & 0x10)
            e.Frame = m.Byte();
        if (bits & 0x20000)
        {
            e.Frame = m.Byte();
            e.Animation = m.Byte();
        }
        if (bits & 0x4000)
            e.Scale = static_cast<float>(m.Word()) / 256.0F;
        if (bits & 0x20000000)
            e.Alpha = m.Fraction();
        if (bits & 0x40000000)
        {
            for (auto &c : e.Color)
                c = m.Fraction();
            e.Radius = m.Short();
        }
        if (bits & 0x10000000)
        {
            e.Parent = m.Short();
            const auto tag = m.Word();
            e.Tag = tag >> 12;
            e.TagExtra = tag & 0xFFF;
            e.AttachAngles = m.Chars(ByteAngle);
        }
        if (bits & 0x2000)
        {
            e.Groups.resize(m.Byte());
            for (auto &g : e.Groups)
                g = static_cast<std::uint8_t>(m.Byte());
        }
        if (bits & 0x20)
        {
            e.FieldD0 = m.Byte();
            e.FieldD4 = m.Byte();
        }
        if ((bits & 0x2010000) == 0x2010000)
            e.Skin = m.Long();
        else if (bits & 0x10000)
            e.Skin = m.Byte();
        else if (bits & 0x2000000)
            e.Skin = static_cast<std::uint32_t>(m.Short());
        if (bits & 0x80000)
        {
            e.Effects = m.Byte();
            if (e.Effects & 0x80)
                e.Effects |= m.Byte() << 8;
            if (e.Effects & 0x8000)
                e.Effects |= m.Word() << 16;
        }
        if (bits & 0x40000)
            e.RenderFx = m.Short();
        constexpr std::array<std::uint32_t, 3> originBits{1, 2, 0x200}, angleBits{0x400, 4, 8};
        for (std::size_t i = 0; i < 3; ++i)
            if (bits & originBits[i])
                e.Origin[i] = static_cast<float>(m.Short()) * 0.125F;
        for (std::size_t i = 0; i < 3; ++i)
            if (bits & angleBits[i])
                e.Angles[i] = e.Effects & 0x10 ? static_cast<float>(m.Short()) * ShortAngle : static_cast<float>(m.Char()) * ByteAngle;
        if (bits & 0x1000000)
            e.OldOrigin = m.Position();
        if (bits & 0x4000000)
            e.Sound = m.Short();
        if (bits & 0x8000000)
            e.Solid = m.Long();
        if (bits & 0x80000000U)
            e.FieldDc = m.Char();
        if (bits & 0x1000)
            previous = static_cast<std::int32_t>(m.Byte());
        return {std::move(e), previous};
    }

    auto ConfigText(int key) const -> std::string_view
    {
        const auto found = _strings.find(key);
        return found != _strings.end() ? std::string_view(found->second) : std::string_view();
    }
    auto ModelName(std::uint32_t model) const -> std::string
    {
        if (model == 0)
            return {};
        const auto name = model < FirstSound - FirstModel ? ConfigText(FirstModel + static_cast<int>(model)) : std::string_view();
        return name.empty() ? '#' + std::to_string(model) : std::string(name);
    }
    auto SoundName(std::uint32_t sound) const -> std::string
    {
        const auto name = sound < 512 ? ConfigText(FirstSound + static_cast<int>(sound)) : std::string_view();
        return name.empty() ? '#' + std::to_string(sound) : std::string(name);
    }

    void WriteEntity(std::int32_t frame, int number, std::string_view change, const Entity *e, std::int32_t previous)
    {
        if (_out.Entities.size() > MaxText)
        {
            _truncated = true;
            return;
        }
        ++_rows;
        Row row(_out.Entities);
        row << frame << number;
        row.Text(change);
        if (e != nullptr)
        {
            row.Text(ModelName(e->Model)) << e->Origin << e->Angles << e->Animation << e->Frame;
            if (previous < 0)
                row.Text({});
            else
                row << previous;
            row << e->Scale << e->Alpha << e->Color << e->Radius << e->Parent << e->Tag << e->TagExtra << e->AttachAngles;
            row.Text(ModelName(e->Model2)) << e->Skin << e->Effects << e->RenderFx << e->Solid;
            // the loop sound: the number of the sound and flags above it
            const auto sound = static_cast<std::uint32_t>(e->Sound) & 0xFFFF;
            row.Text((sound & 0x1FF) ? SoundName(sound & 0x1FF) : std::string()) << (sound & 0xFE00);
            std::string groups;
            for (const auto g : e->Groups)
                groups += (groups.empty() ? "" : " ") + std::to_string(g);
            row.Text(groups) << e->OldOrigin << e->FieldD0 << e->FieldD4 << e->FieldDc;
        }
        else
            _out.Entities.append(36, ',');
        _out.Entities += '\n';
    }

    // ---- frames

    void ReadFrame(Message &m)
    {
        Frame next;
        next.Number = static_cast<std::int32_t>(m.Long());
        const auto delta = static_cast<std::int32_t>(m.Long());
        m.Skip(1);
        m.Skip(m.Byte()); // the visible areas
        const Frame *old = nullptr;
        if (delta > 0)
        {
            old = &_frames[static_cast<std::size_t>(delta) % _frames.size()];
            if (old->Number != delta) // the frame that this one completes was lost
                throw Damaged{};
            next.State = old->State;
            next.Entities = old->Entities;
        }
        if (m.Byte() != 18)
            throw Damaged{};
        ReadPlayer(m, next.State);
        if (m.Byte() != 22)
            throw Damaged{};
        const auto before = _current;
        _current = next.Number;
        while (const auto number = m.Short())
            Console(m, number);
        if (m.Byte() != 23)
            throw Damaged{};
        Surfaces(m, false);
        if (m.Byte() != 19)
            throw Damaged{};
        std::map<int, std::int32_t> previousFrames;
        while (true)
        {
            const auto [bits, number] = EntityHeader(m);
            if (number == 0)
                break;
            if (bits & 0x40)
            {
                next.Entities.erase(number);
                continue;
            }
            auto found = next.Entities.find(number);
            if (found == next.Entities.end())
            {
                const auto baseline = _baselines.find(number);
                found = next.Entities.emplace(number, baseline != _baselines.end() ? baseline->second : Entity{}).first;
            }
            auto [state, previous] = Delta(m, found->second, bits);
            found->second = std::move(state);
            if (previous >= 0)
                previousFrames[number] = previous;
        }
        ++_frameCount;
        WritePlayer(next);
        // what is different from the frame before in the recording, which may not be the one that the delta completes
        static const std::map<int, Entity> none;
        const auto *last = before ? &_frames[static_cast<std::size_t>(*before) % _frames.size()] : nullptr;
        const auto &shown = last != nullptr && last->Number == *before ? last->Entities : none;
        for (const auto &[number, state] : next.Entities)
        {
            const auto seen = shown.find(number);
            const auto previous = previousFrames.find(number);
            if (seen == shown.end() || !(seen->second == state) || previous != previousFrames.end())
                WriteEntity(next.Number, number, seen == shown.end() ? "add" : "change", &state, previous != previousFrames.end() ? previous->second : -1);
        }
        for (const auto &[number, state] : shown)
            if (!next.Entities.contains(number))
                WriteEntity(next.Number, number, "remove", nullptr, -1);
        if (next.Number > 0)
            _frames[static_cast<std::size_t>(next.Number) % _frames.size()] = std::move(next);
        else
            _current = before;
    }

    static void ReadPlayer(Message &m, Player &p)
    {
        const auto bits = m.Word();
        if (bits & 1)
            p.Type = m.Byte();
        if (bits & 2)
            p.Origin = m.Position();
        if (bits & 4)
            p.Velocity = m.Position();
        if (bits & 0x40)
            p.Time = m.Byte();
        if (bits & 8)
            p.Flags = m.Byte();
        if (p.Flags & 0x80) // also when the flags are the ones of the frame before
            p.Flags |= m.Byte() << 8;
        if (bits & 0x20)
        {
            const auto value = m.Word();
            p.Gravity = static_cast<std::int32_t>(value & 0x1FFF);
            p.GravityAxes = value >> 13;
        }
        if (bits & 0x10)
            p.DeltaAngles = m.Angles();
        if (bits & 0x800)
        {
            for (std::size_t i = 0; i < 2; ++i)
                p.ViewOffset[i] = static_cast<float>(m.Char()) * 0.25F;
            p.ViewOffset[2] = static_cast<float>(m.Short()) * 0.25F;
        }
        if (bits & 0x1000)
            p.ViewAngles = m.Angles();
        if (bits & 0x4000)
            p.KickAngles = m.Chars(0.25F);
        if (bits & 0x2000)
        {
            const auto moods = m.Byte();
            p.Mood = moods & 15;
            p.FallbackMood = moods >> 4;
        }
        if (bits & 0x80)
        {
            p.GunOffset = m.Chars(0.25F);
            p.GunAngles = m.Chars(0.25F);
        }
        if (bits & 0x100)
            for (auto &v : p.Blend)
                v = m.Fraction();
        if (bits & 0x200)
            p.Fov = m.Byte();
        if (bits & 0x400)
            p.RenderFlags = m.Byte();
        const auto stats = m.Long();
        for (std::size_t i = 0; i < p.Stats.size(); ++i)
            if (stats >> i & 1)
                p.Stats[i] = m.Short();
    }

    void WritePlayer(const Frame &frame)
    {
        if (_out.Player.size() > MaxText)
        {
            _truncated = true;
            return;
        }
        const auto &p = frame.State;
        // the offset of the view is sent for a player whose gravity goes down along the third axis given here
        struct Axes
        {
            std::array<std::size_t, 3> To;
            float Sign;
        };
        constexpr std::array<Axes, 6> axes{{{{0, 1, 2}, 1}, {{1, 2, 0}, 1}, {{2, 0, 1}, 1}, {{0, 1, 2}, -1}, {{1, 2, 0}, -1}, {{2, 0, 1}, -1}}};
        const auto &a = axes[p.GravityAxes < axes.size() ? p.GravityAxes : 0];
        Vector view;
        for (std::size_t i = 0; i < 3; ++i)
            view[a.To[i]] = p.ViewOffset[i] * (i == 0 ? 1 : a.Sign);
        Row row(_out.Player);
        row << frame.Number << p.Type << p.Origin << p.Velocity << p.ViewAngles << view << p.KickAngles << p.DeltaAngles << p.GunAngles << p.GunOffset
            << p.Blend << p.Fov << p.RenderFlags << p.Flags << p.Time << p.Gravity << p.GravityAxes << p.Mood << p.FallbackMood << p.Stats;
        _out.Player += '\n';
    }

    // ---- events

    void Begin(std::string_view type)
    {
        _writing = _events.size() < MaxText;
        _truncated = _truncated || !_writing;
        if (!_writing)
            return;
        _open = true;
        _eventStart = _events.size();
        _events += _eventCount++ ? ",\n    {\"frame\":" : "\n    {\"frame\":";
        _events += _current ? std::to_string(*_current) : "null"; // null: before the first frame
        _events += ",\"type\":\"";
        (_events += type) += '"';
    }
    void Key(std::string_view name)
    {
        ((_events += ",\"") += name) += "\":";
    }
    template <typename T> void Number(std::string_view name, T value)
    {
        if (!_writing)
            return;
        Key(name);
        Append(_events, value);
    }
    template <std::size_t N> void Numbers(std::string_view name, const std::array<float, N> &values)
    {
        if (!_writing)
            return;
        Key(name);
        for (std::size_t i = 0; i < N; ++i)
        {
            _events += i ? ',' : '[';
            Append(_events, values[i]);
        }
        _events += ']';
    }
    void String(std::string_view name, std::string_view text)
    {
        if (!_writing)
            return;
        Key(name);
        AppendJsonLatin1(_events, text);
    }
    void End()
    {
        if (_writing)
            _events += '}';
        _open = false;
    }
    void TextEvent(std::string_view type, std::string_view text)
    {
        Begin(type);
        String("text", text);
        End();
    }

    void Inventory(Message &m)
    {
        const auto count = m.Short();
        std::string items;
        for (std::int32_t i = 0; i < count; ++i)
        {
            const auto item = m.Short(), amount = m.Short();
            items += (i ? ",[" : "[") + std::to_string(item) + ',' + std::to_string(amount) + ']';
        }
        Begin("inventory");
        if (_writing)
        {
            Key("items");
            ((_events += '[') += items) += ']';
        }
        End();
    }

    void Sound(Message &m)
    {
        const auto bits = m.Byte();
        const auto sound = m.Word();
        Begin("sound");
        String("sound", SoundName(sound));
        if (bits & 1)
            Number("volume", static_cast<float>(m.Byte()) / 63.0F);
        if (bits & 2)
            Number("attenuation", static_cast<float>(m.Byte()) / 63.0F);
        if (bits & 0x10)
            Number("delay", static_cast<float>(m.Byte()) / 1000.0F);
        if (bits & 8)
        {
            const auto source = m.Word();
            Number("entity", source >> 3);
            Number("channel", source & 7);
        }
        if (bits & 4)
            Numbers("position", m.Position());
        if (bits & 0x20)
            Number("field20", static_cast<float>(m.Byte()) / 63.0F);
        if (bits & 0x40)
            Number("field40", static_cast<float>(m.Byte()) / 63.0F);
        if (bits & 0x80)
            Number("field80", m.Byte());
        End();
    }

    /// A temporary effect: its number, the position and the other bytes as they are
    void Effect(Message &m)
    {
        constexpr std::array<int, 26> sizes{8, 10, 10, -1, -1, 13, -1, 9, 12, 6, -1, 8, 7, 10, 7, 6, 9, 15, 7, 16, 8, 7, 7, 12, 12, 17};
        const auto type = m.Byte();
        if (type >= sizes.size() || type == 4)
            throw Damaged{};
        std::uint32_t bits = 0;
        std::size_t size = 0;
        bool hasBits = false, hasPosition = true;
        const auto count = [&](std::initializer_list<std::pair<std::uint32_t, std::size_t>> parts) {
            for (const auto &[bit, bytes] : parts)
                size += bits & bit ? bytes : 0;
        };
        if (sizes[type] > 0)
            size = static_cast<std::size_t>(sizes[type]);
        else
        {
            hasBits = true;
            bits = type == 3 ? m.Word() : m.Byte();
            if (type == 3)
                count({{1, 6}, {2, 1}, {4, 1}, {8, 1}, {0x10, 1}, {0x20, 1}, {0x40, 1}, {0x80, 2}, {0x100, 1}, {0x200, 1}});
            else if (type == 6)
            {
                size = 2;
                count({{1, 6}, {2, 6}, {4, 1}, {8, 2}, {0x10, 1}, {0x20, 2}, {0x40, 2}, {0x80, 1}});
            }
            else
            {
                size = 14;
                count({{1, 1}, {4, 1}, {8, 2}});
            }
            hasPosition = type == 10 || (bits & 1);
        }
        const auto data = m.Raw(size);
        Begin("effect");
        Number("effect", type);
        if (hasBits)
            Number("bits", bits);
        if (hasPosition)
            Numbers("position", Message(data).Position());
        constexpr char hex[] = "0123456789abcdef";
        std::string rest;
        for (const auto b : data.subspan(hasPosition ? 6 : 0))
            (rest += hex[std::to_integer<unsigned>(b) >> 4]) += hex[std::to_integer<unsigned>(b) & 15];
        if (!rest.empty())
            String("data", rest);
        End();
    }

    void Surfaces(Message &m, bool single)
    {
        while (true)
        {
            const auto number = m.Short();
            if (number == -1)
                return;
            const auto bits = m.Byte();
            Begin("surface");
            Number("surface", number);
            for (const auto &[bit, name] : {std::pair{1U, "field1"}, {2U, "field2"}})
                if (bits & bit)
                    Number(name, m.Float());
            if (bits & 4)
                Number("field4", m.Byte());
            for (const auto &[bit, name] : {std::pair{8U, "field8"}, {0x10U, "field10"}, {0x20U, "field20"}})
                if (bits & bit)
                    Number(name, m.Float());
            if (bits & 0x40)
                Number("field40", m.Short());
            End();
            if (single)
                return;
        }
    }

    /// The in-game screens: the text or the drawing commands of each, and the other fields under the bit that says that they are there
    void Console(Message &m, std::int32_t number)
    {
        const auto bits = m.Long();
        Begin("console");
        Number("console", number);
        Number("bits", bits);
        const auto name = [](std::uint32_t bit) {
            std::array<char, 16> text;
            const auto end = std::to_chars(text.data(), text.data() + text.size(), bit, 16).ptr;
            return "field" + std::string(text.data(), end);
        };
        if (bits & 2)
            String("text", m.Text());
        for (const auto bit : {4U, 8U, 0x10U})
            if (bits & bit)
                Number(name(bit), m.Float());
        for (const auto bit : {0x20U, 0x40U})
            if (bits & bit)
                String(name(bit), m.Text());
        for (const auto bit : {0x100U, 0x200U})
            if (bits & bit)
                Number(name(bit), m.Short());
        if (bits & 0x400)
            String(name(0x400), m.Text());
        for (const auto bit : {0x800U, 0x1000U})
            if (bits & bit)
                Number(name(bit), m.Byte());
        if (bits & 0x2000)
        {
            std::array<float, 4> color;
            for (auto &c : color)
                c = m.Fraction();
            Numbers("color", color);
        }
        for (const auto bit : {0x8000U, 0x80U})
            if (bits & bit)
                Number(name(bit), m.Byte());
        if (bits & 0x10000)
            String("name", m.Text());
        if (bits & 0x20000)
        {
            const auto count = m.Byte();
            for (std::uint32_t i = 0; i < count; ++i)
            {
                std::array<float, 10> window;
                window[0] = static_cast<float>(m.Byte());
                for (std::size_t k = 1; k < 6; ++k)
                    window[k] = m.Float();
                for (std::size_t k = 6; k < 10; ++k)
                    window[k] = m.Fraction();
                Numbers("window" + std::to_string(i), window);
            }
        }
        if (bits & 0x40000)
        {
            const auto count = m.Byte();
            for (std::uint32_t i = 0; i < count; ++i)
            {
                std::array<float, 2> change;
                change[0] = static_cast<float>(m.Byte());
                change[1] = m.Float();
                Numbers("windowChange" + std::to_string(i), change);
            }
        }
        if (bits & 0x100000)
            String("appendedText", m.Text());
        if (bits & 0x200000)
            Number(name(0x200000), m.Short());
        if (bits & 0x400000)
        {
            std::array<float, 2> pair;
            for (auto &v : pair)
                v = static_cast<float>(m.Short());
            Numbers(name(0x400000), pair);
        }
        End();
    }

    Dm2State _out;
    std::string _events;
    std::map<int, std::string> _strings;
    std::map<int, Entity> _baselines;
    std::array<Frame, 16> _frames; // as many as the game keeps
    std::optional<std::int32_t> _current;
    std::size_t _frameCount = 0, _baselineCount = 0, _rows = 0, _eventCount = 0, _eventStart = 0;
    bool _truncated = false, _writing = false, _open = false;
};
} // namespace

auto DecodeSinDemo(std::span<const std::byte> bytes) -> Dm2State
{
    return Decoder().Run(bytes);
}
} // namespace Dud
