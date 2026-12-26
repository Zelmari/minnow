#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace minnow {

// Text as people type it in a hurry: small letters without accents, so that
// "Éditeur" becomes "editeur". Knows Latin, Greek and Cyrillic letters.
std::string plain_letters(std::string_view text);

// How well an app fits what was typed, from 0 to 100, or nothing if it does
// not. All words have to be there somewhere. Everything is in plain letters.
// The other words are for example the keywords and the program.
std::optional<double> match_app(std::string_view typed, std::string_view name,
                                std::string_view other);

} // namespace minnow
