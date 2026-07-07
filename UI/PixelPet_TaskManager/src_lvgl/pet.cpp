#include "pet.h"

static const float HUNGER_DECAY = 1.8f;
static const float HAPPY_DECAY  = 0.7f;
static const float ENERGY_DECAY = 0.4f;
static const float ENERGY_REGEN = 3.5f;

static const float TASK_HUNGER  = 35.0f;
static const float TASK_HAPPY   = 25.0f;
static const float TASK_ENERGY  = -15.0f;

Pet pet;

static inline float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 100.0f ? 100.0f : v);
}
static inline bool state_is(const char* s) { return strcmp(pet.state, s) == 0; }

void pet_update(float dt) {
    if (state_is("sleeping")) {
        pet.energy    = clamp01(pet.energy    + ENERGY_REGEN * dt);
        pet.happiness = clamp01(pet.happiness + 0.05f * dt);
        if (pet.energy >= 90.0f) {
            pet.state = "idle";
            pet.state_timer = 0.0f;
        }
        return;
    }

    pet.hunger    = clamp01(pet.hunger    - HUNGER_DECAY * dt);
    pet.happiness = clamp01(pet.happiness - HAPPY_DECAY  * dt);
    pet.energy    = clamp01(pet.energy    - ENERGY_DECAY * dt);

    if (pet.energy <= 0.0f && state_is("idle")) {
        pet.state = "sleeping";
        pet.state_timer = 0.0f;
        return;
    }

    if (!state_is("idle")) {
        pet.state_timer -= dt;
        if (pet.state_timer <= 0.0f) {
            pet.state = "idle";
            pet.state_timer = 0.0f;
        }
    }
}

void pet_complete_task() {
    pet.hunger    = clamp01(pet.hunger    + TASK_HUNGER);
    pet.happiness = clamp01(pet.happiness + TASK_HAPPY);
    pet.energy    = clamp01(pet.energy    + TASK_ENERGY);
    pet.state     = "eat";
    pet.state_timer = 2.5f;
}

const char* pet_sprite_name() {
    if (state_is("sleeping"))                            return "sleep";
    if (state_is("eat"))                                 return "eat";
    if (pet.energy    < 15.0f)                           return "sleep";
    if (pet.has_overdue)                                 return "angry";
    if (pet.hunger    < 20.0f)                           return "hungry";
    if (pet.happiness < 25.0f)                           return "sad";
    if (pet.happiness > 85.0f && pet.energy > 60.0f)    return "excited";
    return "happy";
}

const char* pet_mood_label() {
    if (state_is("sleeping"))  return "Sleeping...";
    if (state_is("eat"))       return "Nom nom!";
    if (pet.energy    < 15.0f) return "So sleepy...";
    if (pet.has_overdue)       return "Do ur tasks!";
    if (pet.hunger    < 20.0f) return "Add a task!";
    if (pet.happiness < 25.0f) return "Sad...";
    if (pet.happiness > 85.0f) return "So happy!";
    return "Chillin'";
}

void send_state() {
    Serial.print("STATE:");
    Serial.print(pet_sprite_name());  Serial.print(":");
    Serial.print(pet_mood_label());   Serial.print(":");
    Serial.print((int)pet.happiness); Serial.print(":");
    Serial.print((int)pet.hunger);    Serial.print(":");
    Serial.print((int)pet.energy);    Serial.print(":");
    Serial.println(pet.state);
}
