#pragma once

#include <array>
#include <string_view>

namespace receipt_scanner::seeds {

// Per-user template constants applied at registration (spec Auth, decided: registration
// seeds THAT user's own categories + "card" and "cash" payment methods -- NOT global migration rows,
// because tenancy is real multi-user; each tenant owns and can edit its own copy).

// "fees & charges", "discounts" and "tax" are where the scanner puts an adjustment line (a
// surcharge, a deal, tax added on top) in its own right; the attributed view folds it into the
// categories of the items it applies to (spec Item attribution).
inline constexpr std::array<std::string_view, 21> kExpenseCategories = {
    "groceries",      "dining/takeaway", "transport", "fuel",           "household",     "utilities",
    "subscriptions",  "insurance",       "health",    "clothing",       "entertainment", "gifts",
    "fees & charges", "discounts",       "tax",       "bonds/deposits", "rewards",       "work-expenses",
    "junk food",      "hobby",           "other",
};

inline constexpr std::array<std::string_view, 4> kIncomeCategories = {
    "salary",
    "interest",
    "dividends/distributions",
    "other-income",
};

inline constexpr std::array<std::string_view, 2> kPaymentMethods = {"card", "cash"};
inline constexpr std::string_view kDefaultPaymentMethod = "card"; // the one with is_default set

} // namespace receipt_scanner::seeds
