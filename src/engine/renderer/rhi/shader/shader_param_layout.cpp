#include "shader_param_layout.hpp"

#include <cctype>
#include <sstream>

namespace Shard::Engine::Rendering {

    namespace {

        std::string Trim(const std::string& s)
        {
            size_t b = 0, e = s.size();
            while (b < e && std::isspace((unsigned char)s[b])) ++b;
            while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
            return s.substr(b, e - b);
        }

        bool IsIdentChar(char c)
        {
            return std::isalnum((unsigned char)c) || c == '_';
        }

        // The declared name of "... uniform <type> <name>[N];", or an empty string for any other line.
        std::string UniformName(const std::string& code)
        {
            const size_t keyword = code.find("uniform");
            if (keyword == std::string::npos)
                return {};
            if (keyword > 0 && IsIdentChar(code[keyword - 1]))
                return {};
            const size_t afterKeyword = keyword + 7;
            if (afterKeyword < code.size() && IsIdentChar(code[afterKeyword]))
                return {};

            const size_t end = code.find_first_of(";[=", afterKeyword);
            if (end == std::string::npos)
                return {};

            size_t nameEnd = end;
            while (nameEnd > afterKeyword && std::isspace((unsigned char)code[nameEnd - 1])) --nameEnd;
            size_t nameBegin = nameEnd;
            while (nameBegin > afterKeyword && IsIdentChar(code[nameBegin - 1])) --nameBegin;
            if (nameBegin == nameEnd || nameBegin == afterKeyword)
                return {};
            return code.substr(nameBegin, nameEnd - nameBegin);
        }

    }

    std::vector<ShaderParamLayoutEntry> ParseShaderParamLayout(const std::string& source)
    {
        std::vector<ShaderParamLayoutEntry> entries;
        std::string group;

        std::istringstream lines(source);
        std::string line;
        while (std::getline(lines, line))
        {
            const size_t comment = line.find("//");
            const std::string code = comment == std::string::npos ? line : line.substr(0, comment);
            const std::string note = comment == std::string::npos ? std::string() : Trim(line.substr(comment + 2));

            if (Trim(code).empty())
            {
                static const std::string kTag = "@group";
                if (note.rfind(kTag, 0) == 0 && (note.size() == kTag.size() || std::isspace((unsigned char)note[kTag.size()])))
                    group = Trim(note.substr(kTag.size()));
                continue;
            }

            const std::string name = UniformName(code);
            if (name.empty())
                continue;

            entries.push_back({ name, group, note });
        }

        return entries;
    }

}
