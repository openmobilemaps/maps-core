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
#include <random>

class IDGenerator {
  private:
    std::random_device rd;
    std::mt19937_64 gen;

  public:
    IDGenerator()
        : gen(rd()) {}

    uint64_t generateId() {
        std::uniform_int_distribution<uint64_t> distribution;
        return distribution(gen);
    }
};
