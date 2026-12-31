#include "theme.h"

Theme theme = {
    .background = 0xFF16161C,
    .text = 0xFFECECF2, // titles, and whatever is under the pointer
    .accent = 0xFF7C9CFF,

    .text_normal = 0xFFC4C4D0,
    .text_dim = 0xFF80808E,
    .text_faint = 0xFF4C4C5A,    // also switches that are off
    .text_selected = 0xFF46547E, // behind it, in a text box
    .accent_hover = 0xFF9AB3FF,
    .accent_text = 0xFF16161C, // on top of the accent

    .card = 0xFF24242C, // buttons, rows, and covers that are missing
    .card_hover = 0xFF3A3A46,
    .card_active = 0xFF4A4A58, // a button in a row, under the pointer
    .card_selected = 0xFF33333E,

    .sidebar = 0xFF111116,
    .sidebar_hover = 0xFF1E1E25,
    .sidebar_selected = 0xFF2B2B35,

    .panel = 0xFF2B2B35, // menus, questions and messages
    .panel_border = 0xFF464654,
    .panel_selected = 0xFF3F3F4D,

    .reader_background = 0xFF0C0C10,
    .shade = 0x99000000, // over everything else while there is a question
    .scroll_bar = 0xFF8A8A98,
    .warning = 0xFFE8B98C,
    .error = 0xFFE88C8C,
};
