#pragma once
#include <Arduino.h>

struct Pet {
    float happiness  = 75.0f;
    float hunger     = 70.0f;
    float energy     = 80.0f;
    const char* state = "idle";
    float state_timer = 0.0f;
    bool  has_overdue = false;
};

extern Pet pet;

void pet_update(float dt);
void pet_complete_task();
const char* pet_sprite_name();
const char* pet_mood_label();
void send_state();
