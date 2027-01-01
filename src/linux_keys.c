#include "linux_keys.h"

#include <stddef.h>

Key linux_key(uint32_t code)
{
    switch (code) {
    case 105: return KEY_LEFT;
    case 106: return KEY_RIGHT;
    case 103: return KEY_UP;
    case 108: return KEY_DOWN;
    case 104: return KEY_PAGE_UP;
    case 57: // space
    case 109: return KEY_PAGE_DOWN;
    case 102: return KEY_HOME;
    case 107: return KEY_END;
    case 96: // on the number pad
    case 28: return KEY_ENTER;
    case 14: return KEY_BACKSPACE;
    case 111: return KEY_DELETE;
    case 1: return KEY_BACK;
    case 59: return KEY_HELP; // F1
    case 63: return KEY_F5;
    // These are places on the keyboard, named after the US layout. For zooming,
    // the number pad works in every layout.
    case 2: return KEY_1;
    case 3: return KEY_2;
    case 4: return KEY_3;
    case KEY_CODE_A: return KEY_A;
    case KEY_CODE_D: return KEY_D;
    case KEY_CODE_F: return KEY_F;
    case 38: return KEY_L;
    case 24: return KEY_O;
    case 19: return KEY_R;
    case 31: return KEY_S;
    case 20: return KEY_T;
    case 13:
    case 78: return KEY_ZOOM_IN;
    case 12:
    case 74: return KEY_ZOOM_OUT;
    case 11:
    case 82: return KEY_ZOOM_RESET;
    default: return KEY_NONE;
    }
}

uint32_t linux_key_by_letter(uint32_t code, char letter)
{
    static const struct {
        char letter;
        uint32_t code;
    } letters[] = {{'a', KEY_CODE_A}, {'d', KEY_CODE_D}, {'f', KEY_CODE_F}, {'v', KEY_CODE_V}};
    const size_t count = sizeof letters / sizeof *letters;
    for (size_t i = 0; letter && i < count; i++)
        if (letters[i].letter == letter)
            return letters[i].code;
    for (size_t i = 0; letter && i < count; i++)
        if (letters[i].code == code)
            return 0; // another letter is there
    return code;
}
