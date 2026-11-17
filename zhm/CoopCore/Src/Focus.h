#pragma once

// Input only for the game window in front.
namespace Focus {
    // Drops keyboard and mouse input while another window is in front, so two
    // games on one PC do not both act on every key (see Focus.cpp).
    void Install();
}
