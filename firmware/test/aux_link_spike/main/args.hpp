#pragma once

// `key=value` arguments of a console command, parsed in place.

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace spike {

class Args {
public:
    static constexpr int kMax = 16;

    /// Split `line` (modified in place) into the command word and its
    /// `key=value` pairs. Returns false on a malformed or excess argument.
    bool parse(char *line)
    {
        m_n = 0;
        m_cmd = nullptr;
        char *save = nullptr;
        for (char *tok = strtok_r(line, " \t\r\n", &save); tok != nullptr; tok = strtok_r(nullptr, " \t\r\n", &save)) {
            if (m_cmd == nullptr) {
                m_cmd = tok;
                continue;
            }
            char *eq = strchr(tok, '=');
            if (eq == nullptr || m_n >= kMax) {
                return false;
            }
            *eq = '\0';
            m_keys[m_n] = tok;
            m_vals[m_n] = eq + 1;
            ++m_n;
        }
        return true;
    }

    const char *cmd() const { return m_cmd != nullptr ? m_cmd : ""; }

    const char *str(const char *key, const char *def) const
    {
        for (int i = 0; i < m_n; ++i) {
            if (strcmp(m_keys[i], key) == 0) {
                return m_vals[i];
            }
        }
        return def;
    }

    uint32_t u32(const char *key, uint32_t def) const
    {
        const char *v = str(key, nullptr);
        return v != nullptr ? static_cast<uint32_t>(strtoul(v, nullptr, 0)) : def;
    }

private:
    char *m_cmd = nullptr;
    const char *m_keys[kMax] = {};
    const char *m_vals[kMax] = {};
    int m_n = 0;
};

} // namespace spike
