#pragma once

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace d2::core::json {

inline std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 4);
    for (unsigned char ch : text) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                std::ostringstream hex;
                hex << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(ch);
                out += hex.str();
            } else {
                out.push_back(static_cast<char>(ch));
            }
        }
    }
    return out;
}

inline std::string quote(std::string_view text) {
    return "\"" + escape(text) + "\"";
}

inline std::string number(double value, int precision = 9) {
    if (!std::isfinite(value)) return "null";
    std::ostringstream os;
    os << std::setprecision(precision) << value;
    return os.str();
}

} // namespace d2::core::json
