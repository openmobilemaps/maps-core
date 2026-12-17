/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "Future.hpp"
#include "FontLoaderResult.h"
#include <string>
#include <utility>
#include <vector>

class FontProvider {
public:
    using FontRequest = std::pair<std::vector<std::string>, std::string>;

    virtual ::djinni::Future<void> preloadFonts(const std::vector<FontRequest> &requests) = 0;

    virtual std::shared_ptr<FontLoaderResult> loadFont(const std::vector<std::string> &fontNames,
                                                       const std::string &text) = 0;
};
