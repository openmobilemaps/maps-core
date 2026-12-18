/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BackgroundGridLayerInterface.h"
#include "BackgroundGridLayer.h"

std::shared_ptr<BackgroundGridLayerInterface> BackgroundGridLayerInterface::create(const Color &color) {
    return std::make_shared<BackgroundGridLayer>(color);
}
