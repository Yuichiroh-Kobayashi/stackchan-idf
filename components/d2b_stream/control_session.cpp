// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/control_session.hpp>
#include <d2b_stream/protocol.hpp>

#include <array>
#include <cstring>
#include <utility>

namespace stackchan::d2b {
namespace {

enum class Kind : std::uint8_t { object, array, string, number, boolean, null };
struct Member { std::string_view key{}; std::uint16_t value{}; std::uint16_t next{0xffff}; };
struct Node {
    Kind kind{};
    std::string_view text{};
    std::uint16_t member{0xffff};
    std::uint16_t element{0xffff};
    std::uint16_t next{0xffff};
};

class Parser {
public:
    static constexpr std::uint16_t none = 0xffff;
    explicit Parser(std::string_view input) : input_(input) {}

    bool parse(std::uint16_t& root)
    {
        if (!valid_utf8()) return false;
        whitespace();
        if (!value(root, 0)) return false;
        whitespace();
        return position_ == input_.size();
    }
    const Node& at(std::uint16_t node) const { return nodes_[node]; }
    bool is(std::uint16_t node, Kind kind) const { return node != none && at(node).kind == kind; }
    std::uint16_t get(std::uint16_t object, std::string_view key) const
    {
        if (!is(object, Kind::object)) return none;
        for (auto member = at(object).member; member != none; member = members_[member].next) {
            if (members_[member].key == key) return members_[member].value;
        }
        return none;
    }
    bool has(std::uint16_t object, std::string_view key) const { return get(object, key) != none; }
    bool string_is(std::uint16_t node, std::string_view expected) const
    {
        return is(node, Kind::string) && at(node).text == expected;
    }
    bool bounded_string(std::uint16_t node, std::size_t minimum, std::size_t maximum) const
    {
        if (!is(node, Kind::string)) return false;
        std::size_t codepoints = 0;
        for (const unsigned char c : at(node).text) {
            if ((c & 0xc0) != 0x80) ++codepoints;
        }
        return codepoints >= minimum && codepoints <= maximum;
    }
    bool bounded_byte_string(std::uint16_t node, std::size_t minimum,
                             std::size_t maximum) const
    {
        return is(node, Kind::string) && at(node).text.size() >= minimum &&
               at(node).text.size() <= maximum;
    }
    bool identifier(std::uint16_t node) const
    {
        if (!bounded_string(node, 1, 128)) return false;
        const auto text = at(node).text;
        auto alnum = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        };
        if (!alnum(text.front())) return false;
        for (char c : text) if (!alnum(c) && c != '.' && c != '_' && c != '-') return false;
        return true;
    }
    bool unsigned32(std::uint16_t node, std::uint32_t& output) const
    {
        if (!is(node, Kind::number)) return false;
        const auto text = at(node).text;
        if (text.empty() || text.find_first_of("-.eE+") != std::string_view::npos) return false;
        std::uint64_t value = 0;
        for (char c : text) {
            if (c < '0' || c > '9' || value > (UINT32_MAX - (c - '0')) / 10) return false;
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        output = static_cast<std::uint32_t>(value);
        return true;
    }
    bool unsigned32_is(std::uint16_t node, std::uint32_t expected) const
    {
        std::uint32_t value{};
        return unsigned32(node, value) && value == expected;
    }
    std::size_t member_count(std::uint16_t object) const
    {
        if (!is(object, Kind::object)) return 0;
        std::size_t count = 0;
        for (auto member = at(object).member; member != none; member = members_[member].next) ++count;
        return count;
    }
    bool fields(std::uint16_t object, std::initializer_list<std::string_view> required,
                std::initializer_list<std::string_view> optional = {}) const
    {
        if (!is(object, Kind::object)) return false;
        for (auto key : required) if (!has(object, key)) return false;
        for (auto member = at(object).member; member != none; member = members_[member].next) {
            bool known = false;
            for (auto key : required) known = known || members_[member].key == key;
            for (auto key : optional) known = known || members_[member].key == key;
            if (!known) return false;
        }
        return true;
    }
    bool member_keys_are_identifiers(std::uint16_t object) const
    {
        if (!is(object, Kind::object)) return false;
        for (auto member = at(object).member; member != none; member = members_[member].next) {
            const auto key = members_[member].key;
            if (key.empty() || key.size() > 128) return false;
            for (std::size_t i = 0; i < key.size(); ++i) {
                const char c = key[i];
                const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
                if ((i == 0 && !alnum) || (i != 0 && !alnum && c != '.' && c != '_' && c != '-')) return false;
            }
        }
        return true;
    }

private:
    bool valid_utf8() const
    {
        for (std::size_t i = 0; i < input_.size();) {
            const auto first = static_cast<unsigned char>(input_[i++]);
            if (first < 0x80) { if (first == 0) return false; continue; }
            unsigned remaining{};
            std::uint32_t codepoint{};
            std::uint32_t minimum{};
            if ((first & 0xe0) == 0xc0) { remaining = 1; codepoint = first & 0x1f; minimum = 0x80; }
            else if ((first & 0xf0) == 0xe0) { remaining = 2; codepoint = first & 0x0f; minimum = 0x800; }
            else if ((first & 0xf8) == 0xf0) { remaining = 3; codepoint = first & 0x07; minimum = 0x10000; }
            else return false;
            if (i + remaining > input_.size()) return false;
            for (unsigned j = 0; j < remaining; ++j) {
                const auto continuation = static_cast<unsigned char>(input_[i++]);
                if ((continuation & 0xc0) != 0x80) return false;
                codepoint = (codepoint << 6) | (continuation & 0x3f);
            }
            if (codepoint < minimum || codepoint > 0x10ffff ||
                (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
        }
        return true;
    }
    void whitespace()
    {
        while (position_ < input_.size() && std::strchr(" \t\r\n", input_[position_])) ++position_;
    }
    bool reserve(std::uint16_t& output, Kind kind)
    {
        if (node_count_ == nodes_.size()) return false;
        output = node_count_++;
        nodes_[output].kind = kind;
        return true;
    }
    bool append(char byte)
    {
        if (arena_used_ == arena_.size()) return false;
        arena_[arena_used_++] = byte;
        return true;
    }
    bool append_codepoint(std::uint32_t cp)
    {
        if (cp <= 0x7f) return append(static_cast<char>(cp));
        if (cp <= 0x7ff) return append(static_cast<char>(0xc0 | cp >> 6)) &&
                                   append(static_cast<char>(0x80 | (cp & 0x3f)));
        if (cp <= 0xffff) return append(static_cast<char>(0xe0 | cp >> 12)) &&
                                     append(static_cast<char>(0x80 | ((cp >> 6) & 0x3f))) &&
                                     append(static_cast<char>(0x80 | (cp & 0x3f)));
        return append(static_cast<char>(0xf0 | cp >> 18)) &&
               append(static_cast<char>(0x80 | ((cp >> 12) & 0x3f))) &&
               append(static_cast<char>(0x80 | ((cp >> 6) & 0x3f))) &&
               append(static_cast<char>(0x80 | (cp & 0x3f)));
    }
    bool hex4(std::uint32_t& output)
    {
        output = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (position_ == input_.size()) return false;
            const char c = input_[position_++];
            unsigned digit{};
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return false;
            output = (output << 4) | digit;
        }
        return true;
    }
    bool string(std::string_view& output)
    {
        if (position_ == input_.size() || input_[position_++] != '"') return false;
        const auto begin = arena_used_;
        while (position_ < input_.size()) {
            const auto c = static_cast<unsigned char>(input_[position_++]);
            if (c == '"') { output = {arena_.data() + begin, arena_used_ - begin}; return true; }
            if (c < 0x20) return false;
            if (c != '\\') { if (!append(static_cast<char>(c))) return false; continue; }
            if (position_ == input_.size()) return false;
            const char escape = input_[position_++];
            switch (escape) {
            case '"': case '\\': case '/': if (!append(escape)) return false; break;
            case 'b': if (!append('\b')) return false; break;
            case 'f': if (!append('\f')) return false; break;
            case 'n': if (!append('\n')) return false; break;
            case 'r': if (!append('\r')) return false; break;
            case 't': if (!append('\t')) return false; break;
            case 'u': {
                std::uint32_t cp{};
                if (!hex4(cp)) return false;
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (position_ + 2 > input_.size() || input_[position_] != '\\' || input_[position_ + 1] != 'u') return false;
                    position_ += 2;
                    std::uint32_t low{};
                    if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                if (!append_codepoint(cp)) return false;
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool value(std::uint16_t& output, unsigned depth)
    {
        if (depth > 12) return false;
        whitespace();
        if (position_ == input_.size()) return false;
        switch (input_[position_]) {
        case '{': return object(output, depth + 1);
        case '[': return array(output, depth + 1);
        case '"': if (!reserve(output, Kind::string)) return false; return string(nodes_[output].text);
        case 't': return literal(output, "true", Kind::boolean);
        case 'f': return literal(output, "false", Kind::boolean);
        case 'n': return literal(output, "null", Kind::null);
        default: return number(output);
        }
    }
    bool literal(std::uint16_t& output, std::string_view text, Kind kind)
    {
        if (input_.substr(position_, text.size()) != text || !reserve(output, kind)) return false;
        position_ += text.size();
        return true;
    }
    bool number(std::uint16_t& output)
    {
        if (!reserve(output, Kind::number)) return false;
        const auto begin = position_;
        if (input_[position_] == '-') ++position_;
        if (position_ == input_.size()) return false;
        if (input_[position_] == '0') ++position_;
        else {
            if (input_[position_] < '1' || input_[position_] > '9') return false;
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
        }
        if (position_ < input_.size() && input_[position_] == '.') {
            ++position_;
            const auto start = position_;
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
            if (start == position_) return false;
        }
        if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
            ++position_;
            if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) ++position_;
            const auto start = position_;
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') ++position_;
            if (start == position_) return false;
        }
        nodes_[output].text = input_.substr(begin, position_ - begin);
        return true;
    }
    bool object(std::uint16_t& output, unsigned depth)
    {
        if (!reserve(output, Kind::object) || input_[position_++] != '{') return false;
        whitespace();
        if (position_ < input_.size() && input_[position_] == '}') { ++position_; return true; }
        std::uint16_t* tail = &nodes_[output].member;
        for (;;) {
            std::string_view key{};
            if (!string(key)) return false;
            for (auto member = nodes_[output].member; member != none; member = members_[member].next)
                if (members_[member].key == key) return false;
            if (member_count_ == members_.size()) return false;
            whitespace();
            if (position_ == input_.size() || input_[position_++] != ':') return false;
            std::uint16_t child{};
            if (!value(child, depth)) return false;
            const auto member = member_count_++;
            members_[member] = {key, child, none};
            *tail = member;
            tail = &members_[member].next;
            whitespace();
            if (position_ == input_.size()) return false;
            if (input_[position_] == '}') { ++position_; return true; }
            if (input_[position_++] != ',') return false;
            whitespace();
        }
    }
    bool array(std::uint16_t& output, unsigned depth)
    {
        if (!reserve(output, Kind::array) || input_[position_++] != '[') return false;
        whitespace();
        if (position_ < input_.size() && input_[position_] == ']') { ++position_; return true; }
        std::uint16_t* tail = &nodes_[output].element;
        for (;;) {
            std::uint16_t child{};
            if (!value(child, depth)) return false;
            *tail = child;
            tail = &nodes_[child].next;
            whitespace();
            if (position_ == input_.size()) return false;
            if (input_[position_] == ']') { ++position_; return true; }
            if (input_[position_++] != ',') return false;
            whitespace();
        }
    }

    std::string_view input_;
    std::size_t position_{};
    // A valid start_stream may contain 32 parameter properties and 32 option
    // properties in the same <=2048-byte message. Keep enough fixed records
    // for that schema maximum without allocating.
    std::array<Node, 80> nodes_{};
    std::array<Member, 80> members_{};
    std::array<char, kMaximumControlMessageSize + 1> arena_{};
    std::uint16_t node_count_{};
    std::uint16_t member_count_{};
    std::size_t arena_used_{};
};

static_assert(sizeof(Parser) <= 7'000);

bool version_string(std::string_view value)
{
    const auto dot = value.find('.');
    if (dot == 0 || dot == std::string_view::npos || dot + 1 == value.size() ||
        value.find('.', dot + 1) != std::string_view::npos) return false;
    auto component = [](std::string_view part) {
        if (part.size() > 1 && part.front() == '0') return false;
        for (char c : part) if (c < '0' || c > '9') return false;
        return true;
    };
    return component(value.substr(0, dot)) && component(value.substr(dot + 1));
}

bool valid_hello(const Parser& p, std::uint16_t root, bool& supports)
{
    if (!p.fields(root, {"type", "protocol", "versions"}, {"client_name", "authentication"}) ||
        !p.string_is(p.get(root, "type"), "hello") ||
        !p.string_is(p.get(root, "protocol"), "d2b-stream")) return false;
    if (p.has(root, "client_name") && !p.bounded_string(p.get(root, "client_name"), 1, 128)) return false;
    if (p.has(root, "authentication")) {
        const auto authentication = p.get(root, "authentication");
        if (!p.fields(authentication, {"scheme", "token"}) ||
            !p.string_is(p.get(authentication, "scheme"), "pairing-token") ||
            !p.bounded_byte_string(p.get(authentication, "token"), 1, 256)) return false;
    }
    const auto versions = p.get(root, "versions");
    if (!p.is(versions, Kind::array)) return false;
    std::array<std::string_view, 16> seen{};
    std::size_t count = 0;
    for (auto item = p.at(versions).element; item != Parser::none; item = p.at(item).next) {
        if (!p.is(item, Kind::string) || count == seen.size() || !version_string(p.at(item).text)) return false;
        for (std::size_t i = 0; i < count; ++i) if (seen[i] == p.at(item).text) return false;
        seen[count++] = p.at(item).text;
        supports = supports || p.at(item).text == "0.1";
    }
    return count != 0;
}

bool valid_parameters(const Parser& p, std::uint16_t parameters)
{
    if (!p.is(parameters, Kind::object) || p.member_count(parameters) > 32 ||
        !p.member_keys_are_identifiers(parameters)) return false;
    std::uint32_t value{};
    if (p.has(parameters, "sample_format") && !p.bounded_string(p.get(parameters, "sample_format"), 1, 64)) return false;
    if (p.has(parameters, "channel_count") &&
        (!p.unsigned32(p.get(parameters, "channel_count"), value) || value < 1 || value > 32)) return false;
    if (p.has(parameters, "channel_mask") && !p.unsigned32(p.get(parameters, "channel_mask"), value)) return false;
    if (p.has(parameters, "samples_per_frame") &&
        (!p.unsigned32(p.get(parameters, "samples_per_frame"), value) || value < 1)) return false;
    if (p.has(parameters, "sample_rate")) {
        const auto rate = p.get(parameters, "sample_rate");
        if (!p.fields(rate, {"numerator", "denominator"}) ||
            !p.unsigned32(p.get(rate, "numerator"), value) ||
            !p.unsigned32(p.get(rate, "denominator"), value)) return false;
    }
    return true;
}

bool exact_pcm(const Parser& p, std::uint16_t parameters)
{
    if (!p.fields(parameters, {"sample_format", "channel_count", "channel_mask", "sample_rate", "samples_per_frame"})) return false;
    const auto rate = p.get(parameters, "sample_rate");
    return p.string_is(p.get(parameters, "sample_format"), "pcm-s16le-interleaved") &&
           p.unsigned32_is(p.get(parameters, "channel_count"), 1) &&
           p.unsigned32_is(p.get(parameters, "channel_mask"), 1) &&
           p.unsigned32_is(p.get(parameters, "samples_per_frame"), 256) &&
           p.fields(rate, {"numerator", "denominator"}) &&
           p.unsigned32_is(p.get(rate, "numerator"), 16000) &&
           p.unsigned32_is(p.get(rate, "denominator"), 1);
}

bool valid_start(const Parser& p, std::uint16_t root)
{
    if (!p.fields(root, {"type", "stream", "profile", "parameters"}, {"options"}) ||
        !p.string_is(p.get(root, "type"), "start_stream") || !p.identifier(p.get(root, "stream")) ||
        !p.identifier(p.get(root, "profile")) || !valid_parameters(p, p.get(root, "parameters"))) return false;
    if (p.has(root, "options")) {
        const auto options = p.get(root, "options");
        if (!p.is(options, Kind::object) || p.member_count(options) > 32) return false;
    }
    return true;
}
bool valid_stop(const Parser& p, std::uint16_t root)
{
    if (!p.fields(root, {"type"}, {"stream_id", "reason"}) ||
        !p.string_is(p.get(root, "type"), "stop_stream")) return false;
    std::uint32_t id{};
    if (p.has(root, "stream_id") && (!p.unsigned32(p.get(root, "stream_id"), id) || id == 0)) return false;
    return !p.has(root, "reason") || p.bounded_string(p.get(root, "reason"), 1, 256);
}
bool valid_ping(const Parser& p, std::uint16_t root)
{
    return p.fields(root, {"type", "correlation"}) &&
           p.string_is(p.get(root, "type"), "ping") && p.bounded_string(p.get(root, "correlation"), 1, 128);
}
void append_json_string(std::string_view input, std::string& output)
{
    constexpr char hex[] = "0123456789abcdef";
    output.push_back('"');
    for (const unsigned char c : input) {
        switch (c) {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (c < 0x20) { output += "\\u00"; output.push_back(hex[c >> 4]); output.push_back(hex[c & 15]); }
            else output.push_back(static_cast<char>(c));
        }
    }
    output.push_back('"');
}

} // namespace

std::optional<std::uint32_t> StreamIdAllocator::allocate()
{
    if (next_ == 0 || next_ > UINT32_MAX) return std::nullopt;
    return static_cast<std::uint32_t>(next_++);
}
bool FragmentAssembler::append(Opcode opcode, std::string_view chunk, bool final,
                               std::string_view& complete)
{
    last_error_ = Error::none;
    if (opcode == Opcode::binary || opcode == Opcode::other ||
        (opcode == Opcode::text && active_) ||
        (opcode == Opcode::continuation && !active_)) {
        reset();
        last_error_ = Error::invalid_opcode;
        return false;
    }
    if (chunk.size() > kMaximumControlMessageSize - used_) {
        reset();
        last_error_ = Error::too_large;
        return false;
    }
    std::memcpy(storage_.data() + used_, chunk.data(), chunk.size());
    used_ += chunk.size();
    if (!final) {
        active_ = true;
        return true;
    }
    storage_[used_] = 0;
    complete = {storage_.data(), used_};
    used_ = 0;
    active_ = false;
    return true;
}
void FragmentAssembler::reset()
{
    used_ = 0;
    active_ = false;
    last_error_ = Error::none;
}

const char* control_error_code(ControlError error)
{
    switch (error) {
    case ControlError::invalid_message: return "invalid_message";
    case ControlError::frame_too_large: return "frame_too_large";
    case ControlError::invalid_state: return "invalid_state";
    case ControlError::unauthorized: return "unauthorized";
    case ControlError::unsupported_version: return "unsupported_version";
    case ControlError::unsupported_profile: return "unsupported_profile";
    case ControlError::unsupported_parameters: return "unsupported_parameters";
    case ControlError::unknown_stream: return "unknown_stream";
    case ControlError::busy: return "busy";
    case ControlError::none: return "";
    }
    return "internal_error";
}

ControlResult ControlSession::receive(std::string_view json, bool binary)
{
    if (binary) return {ControlError::invalid_message, {}};
    if (json.size() > kMaximumControlMessageSize) return {ControlError::frame_too_large, {}};
    Parser p(json);
    std::uint16_t root{};
    if (!p.parse(root) || !p.is(root, Kind::object)) return {ControlError::invalid_message, {}};
    const auto type = p.get(root, "type");
    if (!p.is(type, Kind::string)) return {ControlError::invalid_message, {}};
    const bool hello = p.string_is(type, "hello");
    const bool start = p.string_is(type, "start_stream");
    const bool stop = p.string_is(type, "stop_stream");
    const bool ping = p.string_is(type, "ping");
    bool supports = false;
    if ((hello && !valid_hello(p, root, supports)) || (start && !valid_start(p, root)) ||
        (stop && !valid_stop(p, root)) || (ping && !valid_ping(p, root)) ||
        (!hello && !start && !stop && !ping)) return {ControlError::invalid_message, {}};

    const auto authentication = p.get(root, "authentication");
    if (authentication != Parser::none) {
        close();
        return {ControlError::unauthorized, {}};
    }

    if (state_ == State::connected) {
        if (!hello) return {ControlError::invalid_state, {}};
        if (!supports) return {ControlError::unsupported_version, {}};
        state_ = State::ready;
        return {ControlError::none, R"({"type":"welcome","protocol":"d2b-stream","version":"0.1","max_control_message_size":2048,"max_binary_frame_size":544,"session_state":"ready"})"};
    }
    if (state_ == State::ready) {
        if (ping) {
            std::string reply = R"({"type":"pong","correlation":)";
            append_json_string(p.at(p.get(root, "correlation")).text, reply);
            reply.push_back('}');
            return {ControlError::none, std::move(reply)};
        }
        if (!start) return {ControlError::invalid_state, {}};
        if (!p.string_is(p.get(root, "stream"), "audio-0")) return {ControlError::unknown_stream, {}};
        if (!p.string_is(p.get(root, "profile"), "pcm-audio")) return {ControlError::unsupported_profile, {}};
        if (!exact_pcm(p, p.get(root, "parameters"))) return {ControlError::unsupported_parameters, {}};
        return {ControlError::none, {}, true};
    }
    if (state_ == State::streaming) {
        if (ping) {
            std::string reply = R"({"type":"pong","correlation":)";
            append_json_string(p.at(p.get(root, "correlation")).text, reply);
            reply.push_back('}');
            return {ControlError::none, std::move(reply)};
        }
        if (!stop) return {ControlError::invalid_state, {}};
        if (stop_pending_) return {ControlError::invalid_state, {}};
        if (p.has(root, "stream_id")) {
            std::uint32_t requested{};
            (void)p.unsigned32(p.get(root, "stream_id"), requested);
            if (requested != stream_id_) return {ControlError::unknown_stream, {}};
        }
        stop_pending_ = true;
        return {ControlError::none, {}, false, true};
    }
    return {ControlError::invalid_state, {}};
}
void ControlSession::assign_stream(std::uint32_t id)
{
    stream_id_ = id;
    stop_pending_ = false;
    state_ = State::streaming;
}
void ControlSession::finish_stop()
{
    stream_id_ = 0;
    stop_pending_ = false;
    state_ = State::ready;
}
void ControlSession::close()
{
    stream_id_ = 0;
    stop_pending_ = false;
    state_ = State::closed;
}

} // namespace stackchan::d2b
