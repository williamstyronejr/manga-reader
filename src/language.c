#include "language.h"

#include <string.h>

const Language languages[] = {
    {"sq", "Albanian"}, {"ar", "Arabic"}, {"az", "Azerbaijani"}, {"eu", "Basque"},
    {"be", "Belarusian"}, {"bn", "Bengali"}, {"bg", "Bulgarian"}, {"my", "Burmese"},
    {"ca", "Catalan"}, {"zh", "Chinese (simplified)"}, {"zh-hant", "Chinese (traditional)"},
    {"hr", "Croatian"}, {"cs", "Czech"}, {"da", "Danish"}, {"nl", "Dutch"}, {"en", "English"},
    {"et", "Estonian"}, {"fil", "Filipino"}, {"fi", "Finnish"}, {"fr", "French"},
    {"ka", "Georgian"}, {"de", "German"}, {"el", "Greek"}, {"he", "Hebrew"}, {"hi", "Hindi"},
    {"hu", "Hungarian"}, {"id", "Indonesian"}, {"it", "Italian"}, {"ja", "Japanese"},
    {"kk", "Kazakh"}, {"ko", "Korean"}, {"la", "Latin"}, {"lt", "Lithuanian"}, {"ms", "Malay"},
    {"mn", "Mongolian"}, {"ne", "Nepali"}, {"no", "Norwegian"}, {"fa", "Persian"},
    {"pl", "Polish"}, {"pt", "Portuguese"}, {"pt-br", "Portuguese (Brazil)"},
    {"ro", "Romanian"}, {"ru", "Russian"}, {"sr", "Serbian"}, {"sk", "Slovak"},
    {"es", "Spanish"}, {"es-419", "Spanish (Latin America)"}, {"sv", "Swedish"},
    {"ta", "Tamil"}, {"te", "Telugu"}, {"th", "Thai"}, {"tr", "Turkish"}, {"uk", "Ukrainian"},
    {"ur", "Urdu"}, {"vi", "Vietnamese"},
};
const int language_count = sizeof languages / sizeof *languages;

const char *language_name(const char *code)
{
    for (int i = 0; i < language_count; i++)
        if (strcmp(languages[i].code, code) == 0)
            return languages[i].name;
    return code;
}
