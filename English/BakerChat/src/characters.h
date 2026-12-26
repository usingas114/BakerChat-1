#pragma once
// Single source of truth for the character roster: stable slug (used by the
// frontend and stored in conversations), English display name (shown in the UI
// and used as the speaker name in group chats), and the prompt file stem under
// <exe>\prompts\<file>.md.
//
// The Chinese names that older releases used are no longer accepted; anything
// unknown falls back to the default prompt.
#include <string>

struct CharEntry {
    const char* slug;
    const char* name;
    const char* file;
};

inline const CharEntry kChars[] = {
    { "yifeng",       "Yifeng",            "Yifeng"           },
    { "yujin",        "Ember",             "Ember"            },
    { "perlica",      "Perlica",           "Perlica"          },
    { "bieli",        "Bieli",             "Bieli"            },
    { "kaqier",       "Kaqier",            "Kaqier"           },
    { "camille",      "Camille",           "Camille"          },
    { "aitela",       "Estella",           "Estella"          },
    { "dapan",        "Dapan",             "Dapan"            },
    { "antaer",       "Antal",             "Antal"            },
    { "zhuangfangyi", "Zhuang Fangyi",     "Zhuang_Fangyi"    },
    { "huguang",      "Arclight",          "Arclight"         },
    { "mifei",        "Mifer",             "Mifer"            },
    { "zhouxue",      "Snowshine",         "Snowshine"        },
    { "linuo",        "Lino",              "Lino"             },
    { "tangtang",     "Tangtang",          "Tangtang"         },
    { "jieerpeita",   "Gilberta",          "Gilberta"         },
    { "luoxi",        "Rossi",             "Rossi"            },
    { "langwei",      "Wulfgard",          "Wulfgard"         },
    { "qiuli",        "Qiuli",             "Qiuli"            },
    { "aierdaila",    "Ardelia",           "Ardelia"          },
    { "aiweiwena",    "Aviana",            "Aviana"           },
    { "laiwanting",   "Laevatain",         "Laevatain"        },
    { "yingshi",      "Fluorite",          "Fluorite"         },
    { "jue",          "Jue",               "Jue"              },
    { "saixi",        "Xaihi",             "Xaihi"            },
    { "alieshi",      "Alesh",             "Alesh"            },
    { "chenqianyu",   "Chen Qianyu",       "Chen_Qianyu"      },
    { "junwei",       "Junwei",            "Junwei"           },
    { "lifeng",       "Lifeng",            "Lifeng"           },
    { "niefeisi",     "Nephis",            "Nephis"           },
    { "adaxier",      "Adashir",           "Adashir"          },
    { "si",           "Si",                "Si"               },
    { "tifuluosi",    "Tiflos",            "Tiflos"           },
    { "puqiena",      "Puqiena",           "Puqiena"          },
    { "ailisha",      "Alisa",             "Alisa"            },
    { "minghe",       "Minghe",            "Minghe"           },
    { "masachika",    "Masachika Kuze",    "Masachika_Kuze"   },
    { "tatsuya",      "Tatsuya Kenzaki",   "Tatsuya_Kenzaki"  },
    { "yuki",         "Yuki Suou",         "Yuki_Suou"        },
    { "ayano",        "Ayano Kimishima",   "Ayano_Kimishima"  },
    { "chisaki",      "Chisaki Sarashina", "Chisaki_Sarashina" },
    { "maria",        "Maria",             "Maria"            },
    { "claude",       "Claude-chan",       "Claude-chan"      },
    { "gpt",          "GPT-chan",          "GPT-chan"         },
    { "deepseek",     "DeepSeek-chan",     "DeepSeek-chan"    },
    { "gemini",       "Gemini-chan",       "Gemini-chan"      },
    { "kimi",         "Kimi-chan",         "Kimi-chan"        },
    { "qwen",         "Qwen-chan",         "Qwen-chan"        },
    { "mimino",       "Mimino",            "Mimino"           },
    { "xiaoke",       "Ceobe",             "Ceobe"            },
    { "endministrator", "Endministrator",  "Endministrator"   },
};

inline const size_t kCharCount = sizeof(kChars) / sizeof(kChars[0]);

inline std::string slug_to_name(const std::string& slug) {
    for (const auto& c : kChars) {
        if (slug == c.slug) return c.name;
    }
    return "";
}

inline std::string name_to_slug(const std::string& name) {
    for (const auto& c : kChars) {
        if (name == c.name) return c.slug;
    }
    return "";
}

// Prompt file stem for a character slug; unknown slugs keep the raw value so a
// custom prompt file can still be dropped into prompts/ and used by slug.
inline std::string char_file_for_slug(const std::string& slug) {
    for (const auto& c : kChars) {
        if (slug == c.slug) return c.file;
    }
    return slug;
}

// Prompt file stem for a display name; unknown names return empty.
inline std::string char_file_for_name(const std::string& name) {
    for (const auto& c : kChars) {
        if (name == c.name) return c.file;
    }
    return "";
}
