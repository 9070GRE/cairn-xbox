#include "cairn/inspect.hpp"

#include <cctype>
#include <cstdio>
#include <string_view>

namespace cairn {

namespace {

bool endsWithIgnoreCase(const std::string& value, std::string_view suffix) {
    if (value.size() < suffix.size()) {
        return false;
    }
    const std::size_t start = value.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(value[start + i]);
        unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<unsigned char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<unsigned char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

std::string hex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

std::string hex64(std::uint64_t value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
    return std::string(buffer);
}

void appendEscaped(std::string& out, const std::string& value) {
    out.push_back('"');
    for (const char raw : value) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char esc[8] = {};
                    std::snprintf(esc, sizeof(esc), "\\u%04X", static_cast<unsigned int>(c));
                    out += esc;
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    out.push_back('"');
}

void fillXisoOutcome(InspectionResult& result, bool parsed, const std::string& parseError) {
    if (parsed) {
        result.ok = true;
        result.hasXiso = true;
        result.format = GameFormat::Xiso;
        if (result.xiso.hasDefaultXbe && result.xiso.defaultXbeParsed) {
            result.hasXbe = true;
            result.xbe = result.xiso.defaultXbe;
            result.status = "XISO parsed";
        } else if (result.xiso.hasDefaultXbe) {
            result.error = result.xiso.defaultXbeError;
            result.status = "XISO parsed; default.xbe unreadable";
        } else {
            result.status = "XISO parsed; default.xbe not found";
        }
        return;
    }
    result.ok = false;
    result.error = parseError;
    if (parseError.find("signature not found") != std::string::npos) {
        result.format = GameFormat::Iso;
        result.status = "Not an XDVDFS Xbox disc image";
    } else {
        result.format = GameFormat::Error;
        result.status = "Parse failed";
    }
}

}  // namespace

const char* formatToString(GameFormat format) {
    switch (format) {
        case GameFormat::Xbe: return "XBE";
        case GameFormat::Xiso: return "XISO";
        case GameFormat::Iso: return "ISO";
        case GameFormat::Error:
        case GameFormat::Unknown:
        default: return "ERR";
    }
}

InspectionResult inspectGameFile(const ByteReader& reader, const std::string& displayName) {
    InspectionResult result;
    result.displayName = displayName;
    result.fileSize = reader.size();

    const bool extXbe = endsWithIgnoreCase(displayName, ".xbe");
    const bool extXiso = endsWithIgnoreCase(displayName, ".xiso");
    const bool extIso = endsWithIgnoreCase(displayName, ".iso");

    if (extXbe) {
        result.format = GameFormat::Xbe;
        std::string parseError;
        if (parseXbe(reader, result.xbe, parseError)) {
            result.ok = true;
            result.hasXbe = true;
            result.status = "XBE parsed";
        } else {
            result.ok = false;
            result.format = GameFormat::Error;
            result.error = parseError;
            result.status = "Parse failed";
        }
        return result;
    }

    if (extXiso || extIso) {
        std::string parseError;
        const bool parsed = parseXiso(reader, result.xiso, parseError);
        fillXisoOutcome(result, parsed, parseError);
        return result;
    }

    // No known extension: sniff the magic bytes.
    std::uint32_t magic = 0;
    if (reader.size() >= 4 && reader.readU32LE(0, magic) && magic == kXbeMagic) {
        result.format = GameFormat::Xbe;
        std::string parseError;
        if (parseXbe(reader, result.xbe, parseError)) {
            result.ok = true;
            result.hasXbe = true;
            result.status = "XBE parsed";
        } else {
            result.ok = false;
            result.format = GameFormat::Error;
            result.error = parseError;
            result.status = "Parse failed";
        }
        return result;
    }

    std::string parseError;
    const bool parsedXiso = parseXiso(reader, result.xiso, parseError);
    if (parsedXiso) {
        fillXisoOutcome(result, true, parseError);
        return result;
    }

    result.ok = false;
    result.format = GameFormat::Unknown;
    result.status = "Unsupported file";
    result.error = "Unsupported file type; expected .xbe, .xiso, or .iso";
    return result;
}

std::string toText(const InspectionResult& result) {
    std::string out;
    auto line = [&out](const std::string& text) {
        out += text;
        out.push_back('\n');
    };

    line("File: " + result.displayName);
    line("Size: " + std::to_string(result.fileSize) + " bytes");
    line(std::string("Format: ") + formatToString(result.format));
    line("Status: " + result.status);
    if (!result.error.empty()) {
        line("Error: " + result.error);
    }

    if (result.hasXbe) {
        const XbeInfo& xbe = result.xbe;
        line("Title: " + xbe.titleName);
        line("Title ID: " + (xbe.hasTitleId ? formatTitleId(xbe.titleId) : std::string("--------")));
        line("Base address: " + hex32(xbe.baseAddress));
        line("Entry point: " + hex32(xbe.entryPoint) +
             " (raw " + hex32(xbe.entryPointRaw) +
             ", retail " + hex32(xbe.entryPointRetail) +
             ", debug " + hex32(xbe.entryPointDebug) + ")");
        line("Kernel thunk: " + hex32(xbe.kernelThunkAddress) +
             " (raw " + hex32(xbe.kernelThunkRaw) + ")");
        line(std::string("Build: ") + (xbe.isDebugBuild ? "debug" : "retail"));
        line("Image size: " + std::to_string(xbe.sizeOfImage) + " bytes");
        line("Sections: " + std::to_string(xbe.sections.size()));
        for (std::size_t i = 0; i < xbe.sections.size(); ++i) {
            const XbeSection& section = xbe.sections[i];
            line("  [" + std::to_string(i) + "] " +
                 (section.name.empty() ? std::string("(unnamed)") : section.name) +
                 " flags=" + hex32(section.flags) +
                 " vaddr=" + hex32(section.virtualAddress) +
                 " vsize=" + hex32(section.virtualSize) +
                 " raw=" + hex32(section.rawAddress) +
                 " rawsize=" + hex32(section.rawSize));
        }
    }

    if (result.hasXiso) {
        const XisoInfo& xiso = result.xiso;
        line("Partition offset: " + hex64(xiso.partitionOffset) +
             " (descriptor at " + hex64(xiso.magicOffset) + ")");
        line("Root table: sector " + std::to_string(xiso.rootSector) +
             ", " + std::to_string(xiso.rootSize) + " bytes");
        line("Root files: " + std::to_string(xiso.fileCount) +
             " (directories: " + std::to_string(xiso.directoryCount) + ")");
        for (const std::string& name : xiso.fileNames) {
            line("  " + name);
        }
        if (xiso.hasDefaultXbe) {
            line("default.xbe: offset " + hex64(xiso.defaultXbeOffset) +
                 ", " + std::to_string(xiso.defaultXbeSize) + " bytes, " +
                 (xiso.defaultXbeParsed ? "parsed" : "unreadable"));
            if (!xiso.defaultXbeError.empty()) {
                line("default.xbe error: " + xiso.defaultXbeError);
            }
        } else {
            line("default.xbe: not found");
        }
    }

    return out;
}

std::string toJson(const InspectionResult& result) {
    std::string json;
    json.reserve(2048);
    json.push_back('{');
    bool first = true;

    auto separator = [&json, &first]() {
        if (!first) {
            json.push_back(',');
        }
        first = false;
    };
    auto stringField = [&](const char* key, const std::string& value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        appendEscaped(json, value);
    };
    auto numberField = [&](const char* key, std::uint64_t value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        json += std::to_string(value);
    };
    auto boolField = [&](const char* key, bool value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        json += value ? "true" : "false";
    };

    boolField("ok", result.ok);
    stringField("format", formatToString(result.format));
    stringField("displayName", result.displayName);
    numberField("fileSize", result.fileSize);
    stringField("status", result.status);
    stringField("error", result.error);
    boolField("hasXbe", result.hasXbe);
    boolField("hasXiso", result.hasXiso);

    const XbeInfo& xbe = result.xbe;
    stringField("title", result.hasXbe ? xbe.titleName : std::string());
    stringField("titleId", (result.hasXbe && xbe.hasTitleId) ? formatTitleId(xbe.titleId) : std::string());
    boolField("isDebug", result.hasXbe && xbe.isDebugBuild);
    numberField("baseAddress", xbe.baseAddress);
    numberField("entryPoint", xbe.entryPoint);
    numberField("entryPointRaw", xbe.entryPointRaw);
    numberField("entryPointRetail", xbe.entryPointRetail);
    numberField("entryPointDebug", xbe.entryPointDebug);
    numberField("kernelThunk", xbe.kernelThunkAddress);
    numberField("kernelThunkRaw", xbe.kernelThunkRaw);
    numberField("sizeOfImage", xbe.sizeOfImage);
    numberField("sizeOfHeaders", xbe.sizeOfHeaders);
    numberField("certificateAddress", xbe.certificateAddress);
    numberField("sectionHeadersAddress", xbe.sectionHeadersAddress);
    numberField("initFlags", xbe.initFlags);
    numberField("sections", xbe.sections.size());

    separator();
    json += "\"sectionList\":[";
    for (std::size_t i = 0; i < xbe.sections.size(); ++i) {
        if (i > 0) {
            json.push_back(',');
        }
        const XbeSection& section = xbe.sections[i];
        json += "{\"name\":";
        appendEscaped(json, section.name);
        json += ",\"flags\":" + std::to_string(section.flags);
        json += ",\"vaddr\":" + std::to_string(section.virtualAddress);
        json += ",\"vsize\":" + std::to_string(section.virtualSize);
        json += ",\"raw\":" + std::to_string(section.rawAddress);
        json += ",\"size\":" + std::to_string(section.rawSize);
        json.push_back('}');
    }
    json.push_back(']');

    const XisoInfo& xiso = result.xiso;
    numberField("partitionOffset", xiso.partitionOffset);
    numberField("magicOffset", xiso.magicOffset);
    numberField("rootSector", xiso.rootSector);
    numberField("rootSize", xiso.rootSize);
    numberField("fileCount", xiso.fileCount);
    numberField("directoryCount", xiso.directoryCount);
    numberField("skippedEntries", xiso.skippedEntries);
    boolField("defaultXbeFound", xiso.hasDefaultXbe);
    boolField("defaultXbeParsed", xiso.defaultXbeParsed);
    numberField("defaultXbeOffset", xiso.defaultXbeOffset);
    numberField("defaultXbeSize", xiso.defaultXbeSize);
    stringField("defaultXbeError", xiso.defaultXbeError);

    separator();
    json += "\"files\":[";
    for (std::size_t i = 0; i < xiso.fileNames.size(); ++i) {
        if (i > 0) {
            json.push_back(',');
        }
        appendEscaped(json, xiso.fileNames[i]);
    }
    json.push_back(']');

    json.push_back('}');
    return json;
}

}  // namespace cairn
