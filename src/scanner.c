#define HTML_CASE_SENSITIVE_TAGS
#define HTML_ANY_CASE_END_TAGS
#define HTML_CUSTOM_START_TAG
#define HTML_NO_ENTRY_POINTS
#include "html/scanner.c"

enum {
    TEMPLATE_START_TAG_NAME = HTML_TOKEN_COUNT,
    TEXT_FRAGMENT,
    INTERPOLATION_TEXT,
    RAW_TEMPLATE_START_TAG_NAME,
    RAW_BLOCK_START_TAG_NAME,
};

// Looks ahead through the attributes of a start tag for a `lang` attribute
// whose value is not `html`. Must be called after `mark_end`. Where it finds no `lang`, it stops at the tag's end and
// says whether a `/` stands there.
static bool scan_has_non_html_lang(TSLexer *lexer, bool *self_closing) {
    *self_closing = false;
    while (!lexer->eof(lexer)) {
        while (iswspace(lexer->lookahead) || lexer->lookahead == '/') {
            *self_closing = lexer->lookahead == '/';
            advance(lexer);
        }
        // A `<` here starts another tag; going on would rescan the rest of the file for each one.
        if (lexer->lookahead == '>' || lexer->lookahead == '<' || lexer->eof(lexer)) {
            return false;
        }

        char name[5];
        unsigned name_length = 0;
        while (!lexer->eof(lexer) && !iswspace(lexer->lookahead) && lexer->lookahead != '=' &&
               lexer->lookahead != '>' && lexer->lookahead != '/') {
            if (name_length < sizeof(name)) {
                name[name_length] = (char)towlower(lexer->lookahead);
            }
            name_length++;
            advance(lexer);
        }
        bool is_lang = name_length == 4 && strncmp(name, "lang", 4) == 0;

        while (iswspace(lexer->lookahead)) {
            advance(lexer);
        }
        if (lexer->lookahead != '=') {
            continue;
        }
        advance(lexer);
        while (iswspace(lexer->lookahead)) {
            advance(lexer);
        }

        int32_t quote = 0;
        if (lexer->lookahead == '"' || lexer->lookahead == '\'') {
            quote = lexer->lookahead;
            advance(lexer);
        }

        char value[5];
        unsigned value_length = 0;
        while (!lexer->eof(lexer) &&
               (quote ? lexer->lookahead != quote : !iswspace(lexer->lookahead) && lexer->lookahead != '>')) {
            if (value_length < sizeof(value)) {
                value[value_length] = (char)towlower(lexer->lookahead);
            }
            value_length++;
            advance(lexer);
        }
        if (quote && lexer->lookahead == quote) {
            advance(lexer);
        }

        if (is_lang) {
            return value_length > 0 && !(value_length == 4 && strncmp(value, "html", 4) == 0);
        }
    }
    return false;
}

static TSSymbol html_start_tag_symbol(const Tag *tag, TSLexer *lexer, const bool *valid_symbols) {
    bool self_closing;
    switch (tag->type) {
        case TEMPLATE:
            return valid_symbols[RAW_TEMPLATE_START_TAG_NAME] && scan_has_non_html_lang(lexer, &self_closing)
                       ? RAW_TEMPLATE_START_TAG_NAME
                       : TEMPLATE_START_TAG_NAME;
        case SCRIPT:
            return SCRIPT_START_TAG_NAME;
        case STYLE:
            return STYLE_START_TAG_NAME;
        default:
            return START_TAG_NAME;
    }
}

// The expression of `{{ }}`: everything up to the first `}}`, tags and `<` included, as Vue reads it.
static bool scan_interpolation_text(TSLexer *lexer) {
    bool has_text = false;

    while (iswspace(lexer->lookahead)) {
        skip(lexer);
    }

    lexer->result_symbol = INTERPOLATION_TEXT;
    while (!lexer->eof(lexer)) {
        if (lexer->lookahead == '}') {
            lexer->mark_end(lexer);
            advance(lexer);
            if (lexer->lookahead == '}') {
                return has_text;
            }
        } else {
            advance(lexer);
        }
        has_text = true;
    }
    // Unclosed: the rest is the expression and `}}` is missing. Failing would rescan it from every `{{`.
    lexer->mark_end(lexer);
    return has_text;
}

// A run of text up to a tag, an interpolation or a line break before a tag. Returns false, having possibly skipped
// whitespace, where there is none.
static bool scan_text_fragment(TSLexer *lexer) {
    bool advanced_once = false;

    lexer->result_symbol = TEXT_FRAGMENT;
    while (!lexer->eof(lexer)) {
        switch (lexer->lookahead) {
            case '<':
                lexer->mark_end(lexer);
                advance(lexer);
                if (iswalpha(lexer->lookahead) || lexer->lookahead == '!' || lexer->lookahead == '?' ||
                    lexer->lookahead == '/') {
                    return advanced_once;
                }
                advanced_once = true;
                break;

            case '{':
                lexer->mark_end(lexer);
                advance(lexer);
                if (lexer->lookahead == '{') {
                    return advanced_once;
                }
                advanced_once = true;
                break;

            case '\r':
                advance(lexer);
                // Mirror `default` case behavior if this is _not_ a CRLF, otherwise fallthrough and handle newline
                if (lexer->lookahead != '\n') {
                    advanced_once = true;
                    advance(lexer);
                    break;
                }
            case '\n':
                lexer->mark_end(lexer);
                while (iswspace(lexer->lookahead)) {
                    if (advanced_once) {
                        advance(lexer);
                    } else {
                        skip(lexer);
                    }
                }
                if (lexer->lookahead == '<' || lexer->lookahead == '>') {
                    return advanced_once;
                }
                break;

            default:
                advanced_once = true;
                advance(lexer);
                break;
        }
    }

    lexer->mark_end(lexer);
    return advanced_once;
}

// A top-level element of no HTML name and a lowercase one is a custom block of the single-file component.
static bool is_custom_block(const Scanner *scanner) {
    const Tag *tag = &scanner->tags.contents[scanner->tags.size - 1];
    return scanner->tags.size == 1 && tag->type == CUSTOM && tag->custom_tag_name.size > 0 &&
           tag->custom_tag_name.contents[0] >= 'a' && tag->custom_tag_name.contents[0] <= 'z';
}

// Consumes the name of `tag`, in either case, and reports whether a tag name ends right after it.
static bool scan_block_name(TSLexer *lexer, const Tag *tag) {
    // A name cut for being too long ends in a hash, so it matches by its kept bytes only.
    uint32_t size = tag->custom_tag_name.size;
    uint32_t i = 0;
    while (i < size && lexer->lookahead < 0x80 &&
           fold_case((char)lexer->lookahead) == fold_case(tag->custom_tag_name.contents[i])) {
        advance(lexer);
        i++;
    }
    return i == size && (lexer->eof(lexer) || iswspace(lexer->lookahead) || lexer->lookahead == '>');
}

// The content of a custom block, up to its end tag.
static bool scan_raw_block_text(const Tag *tag, TSLexer *lexer) {
    bool has_text = false;

    lexer->result_symbol = RAW_TEXT;
    while (!lexer->eof(lexer)) {
        if (lexer->lookahead != '<') {
            advance(lexer);
            has_text = true;
            continue;
        }
        lexer->mark_end(lexer);
        advance(lexer);
        if (lexer->lookahead == '/') {
            advance(lexer);
            if (scan_block_name(lexer, tag)) {
                return has_text;
            }
        }
        has_text = true;
    }

    lexer->mark_end(lexer);
    return has_text;
}

// Consumes the attributes of a start tag and its `>`, and reports whether content follows: not for a self-closing or
// unfinished tag. A `<` ends the search so that unfinished tags do not rescan the file.
static bool scan_start_tag_end(TSLexer *lexer) {
    bool slash = false;

    while (!lexer->eof(lexer)) {
        int32_t c = lexer->lookahead;
        if (c == '>') {
            advance(lexer);
            return !slash;
        }
        if (c == '<') {
            return false;
        }
        slash = c == '/';
        advance(lexer);
        if (c != '=') {
            continue;
        }
        while (iswspace(lexer->lookahead)) {
            advance(lexer);
        }
        int32_t quote = lexer->lookahead;
        if (quote == '"' || quote == '\'') {
            advance(lexer);
            while (!lexer->eof(lexer) && lexer->lookahead != quote) {
                advance(lexer);
            }
            advance(lexer);
        } else {
            while (!lexer->eof(lexer) && !iswspace(lexer->lookahead) && lexer->lookahead != '>' &&
                   lexer->lookahead != '<') {
                advance(lexer);
            }
        }
    }
    return false;
}

// Whether the end tag of a custom block follows before another start tag of its name. Without it the block is read as
// markup; stopping at the next one keeps many unclosed ones from taking quadratic time.
static bool has_block_end(TSLexer *lexer, const Tag *tag) {
    while (!lexer->eof(lexer)) {
        if (lexer->lookahead != '<') {
            advance(lexer);
            continue;
        }
        advance(lexer);
        bool closing = lexer->lookahead == '/';
        if (closing) {
            advance(lexer);
        }
        if (scan_block_name(lexer, tag)) {
            return closing;
        }
    }
    return false;
}

// Whether a custom block holds raw text. One in another language does, whatever follows. Without a `lang` it needs its
// end tag, and is otherwise read as markup.
static bool is_raw_block(TSLexer *lexer, const Tag *tag) {
    bool self_closing;
    if (scan_has_non_html_lang(lexer, &self_closing)) {
        return true;
    }
    // The lookahead is past a `/` here, so a self-closing tag is told apart first.
    return !(self_closing && lexer->lookahead == '>') && scan_start_tag_end(lexer) && has_block_end(lexer, tag);
}

static bool scan_vue(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    bool is_error_recovery = valid_symbols[START_TAG_NAME] && valid_symbols[RAW_TEXT];
    if (!is_error_recovery && valid_symbols[INTERPOLATION_TEXT]) {
        return scan_interpolation_text(lexer);
    }
    if (!is_error_recovery && valid_symbols[TEXT_FRAGMENT] && lexer->lookahead != '<' &&
        !in_void_element(scanner, valid_symbols)) {
        if (scan_text_fragment(lexer)) {
            return true;
        }
    }
    if (!is_error_recovery && valid_symbols[RAW_TEXT] && !valid_symbols[START_TAG_NAME] &&
        !valid_symbols[END_TAG_NAME] && scanner->tags.size > 0 && array_back(&scanner->tags)->type == CUSTOM) {
        return scan_raw_block_text(array_back(&scanner->tags), lexer);
    }
    bool found = scan(scanner, lexer, valid_symbols);
    if (found && !is_error_recovery && lexer->result_symbol == START_TAG_NAME &&
        valid_symbols[RAW_BLOCK_START_TAG_NAME] && is_custom_block(scanner) &&
        is_raw_block(lexer, array_back(&scanner->tags))) {
        lexer->result_symbol = RAW_BLOCK_START_TAG_NAME;
    }
    return found;
}

void *tree_sitter_vue_external_scanner_create() { return ts_calloc(1, sizeof(Scanner)); }

bool tree_sitter_vue_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    return scan_vue((Scanner *)payload, lexer, valid_symbols);
}

unsigned tree_sitter_vue_external_scanner_serialize(void *payload, char *buffer) {
    return serialize((Scanner *)payload, buffer);
}

void tree_sitter_vue_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {
    deserialize((Scanner *)payload, buffer, length);
}

void tree_sitter_vue_external_scanner_destroy(void *payload) { destroy((Scanner *)payload); }
