#pragma once
// Vehicles (data only), simulated by the physics package (packages/me.physics, on Jolt's vehicle constraint).
//
// A vehicle is one dynamic body (Collider + RigidBody) with a Vehicle; its wheels are entities with a VehicleWheel,
// usually the wheels of the model attached to the body (Attachment). The wheels have no bodies of their own: each looks
// for the ground under it, and suspension, engine and tires push the vehicle's body.
//
// Who drives: the player who owns the vehicle (World::setOwner). That client writes the driver's controls into its copy
// of the Vehicle and sees the vehicle react at once (client-side prediction, src/VehicleNet.h); the server simulates it
// from the same controls and corrects it. A vehicle without an owner is driven by whoever writes the controls on the
// server (computer drivers). Other clients get the body's Transform and the few values of VehicleState, and turn,
// steer and spring the wheels themselves: a wheel costs no traffic while it rolls.
//
// docs/design/vehicles.md
#include <cstdint>

#include "me/core/Types.h"

namespace me {

enum class VehicleKind : uint32_t {
    Wheeled = 0,
    Motorcycle = 1,  // leans into bends and is held upright while its wheels are on the ground
    Tracked = 2,     // a tank, an excavator: the wheels on each side turn together and it steers by their difference
};

struct Vehicle {
    uint32_t type = 0;            // VehicleKind
    // ---- the driver's controls (not replicated: the owner's client sends them; the server writes what it used)
    float throttle = 0.0f;        // -1..1: gas; below 0 brakes and then drives backwards (autoReverse)
    float steer = 0.0f;           // -1..1: left .. right
    float brake = 0.0f;           // 0..1
    float handbrake = 0.0f;       // 0..1
    float clutch = 0.0f;          // 0..1: how far the pedal is down (manual gears)
    int32_t gear = 0;             // manual gears: -1 reverse, 0 neutral, 1.. forward
    // ---- engine
    uint32_t engineOn = 1;        // 0: gives no torque (no fuel, broken)
    float maxTorque = 300.0f;     // N·m at peakRpm
    float minRpm = 1000.0f;       // idle
    float maxRpm = 6000.0f;
    float peakRpm = 4000.0f;      // where it gives maxTorque
    float torqueAtMin = 0.8f;     // share of maxTorque at a standstill of the engine ...
    float torqueAtMax = 0.8f;     // ... and at maxRpm
    float engineInertia = 0.5f;   // kg·m²: how slowly it revs
    float engineDamping = 0.2f;   // how much it brakes without gas
    // ---- gears
    uint32_t manualGears = 0;     // 0: shifts by itself; 1: `gear` and `clutch` of the driver
    uint32_t autoReverse = 1;     // automatic: throttle against the direction of travel brakes first
    uint32_t gears = 5;           // forward gears, spaced evenly from firstGear to topGear
    float firstGear = 2.66f;      // engine turns per turn of the gear box's output
    float topGear = 0.74f;
    float reverseGear = 2.9f;
    char gearRatios[64] = {};     // "2.66 1.78 1.3 1 0.74": every forward gear given instead (gears, firstGear, topGear unused)
    float finalDrive = 3.42f;     // gear box turns per turn of the wheels
    float shiftUpRpm = 4000.0f;
    float shiftDownRpm = 2000.0f;
    float shiftTime = 0.5f;       // s without torque while shifting
    float clutchTime = 0.3f;      // s until the clutch grips again
    float shiftDelay = 0.5f;      // s before it may shift again
    float clutchStrength = 10.0f;  // kg·m²/s
    // Limited slip: how much faster one wheel of an axle (one axle of the vehicle) may turn than the other before all
    // torque goes to the slower one; 0 = open differential, just above 1 = nearly locked.
    float wheelSlipRatio = 0.0f;
    float axleSlipRatio = 0.0f;
    // ---- handling
    float tractionControl = 1.0f;  // 0..1: less gas while the driven wheels spin (0 = burn rubber)
    float steerTime = 0.15f;      // s from straight to full lock (keys feel like a wheel)
    float steerHalfSpeed = 30.0f;  // m/s at which the wheels turn only half as far; 0 = the same at any speed
    float downforce = 0.0f;       // N per (m/s)², pressing it to its own underside
    float drag = 0.4f;            // N per (m/s)² of air
    float maxTilt = 0.0f;         // radians it may lean from upright (0 = may roll over)
    // ---- motorcycle
    uint32_t balance = 1;         // 0: nothing holds it up, it falls over (no rider, a crash)
    float maxLean = 0.785f;       // radians in a bend; it steers no further than that lean carries
    float leanFrequency = 3.0f;   // Hz: how quickly it leans, whatever it weighs
    float leanDamping = 1.0f;     // 0 = sways, 1 = without overshooting
    // ---- tracks
    float trackInertia = 10.0f;   // kg·m² of a track with its wheels, at its driving wheel
    float trackDamping = 0.5f;    // how much a track slows down by itself
    float trackTurn = 0.6f;       // speed of the inner track at full lock, as a share of the outer one's
    float pivotSpeed = 2.0f;      // m/s of the tracks when it turns on the spot (steering without gas); 0 = it cannot
};

struct VehicleWheel {
    // The vehicle it belongs to; kInvalidEntity = the entity it is attached to (Attachment::parent).
    EntityId vehicle = kInvalidEntity;
    Vec3 position;                // the wheel's center at rest in the vehicle's space; an attached wheel: where it is attached
    char bone[64] = {};           // a bone of the vehicle's model that shows the wheel (package me.animation), "" = this entity
    float radius = 0.35f;         // m
    float width = 0.22f;
    float inertia = 0.0f;         // kg·m²; 0 = from the radius
    // ---- suspension: standing still the wheel is where it was modeled, whatever the vehicle weighs
    float travelUp = 0.15f;       // m it can move up from there
    float travelDown = 0.15f;     // m it can hang down (never more than the spring reaches)
    float springFrequency = 1.6f;  // Hz: ~1.2 soft, 1.6 road car, 3 race car
    float springDamping = 0.5f;   // 0 = keeps bouncing, 1 = none
    float antiRoll = 8000.0f;     // N per m of difference between the two wheels of the axle
    // ---- what it does
    float maxSteer = 0.0f;        // radians at full lock; below 0 = steers the other way (rear wheels)
    float drive = 0.0f;           // share of the engine's torque (relative to the other wheels'); 0 = not driven
    float brakeTorque = 1500.0f;  // N·m
    float handbrakeTorque = 0.0f;
    float grip = 1.0f;            // of the tire along its direction: 1 = a road car's, on ground with a friction of 0.2 or more ...
    float sideGrip = 1.0f;        // ... and across it (smoother ground is slippery: ice 0.03)
    // ---- state. slip, skid: written by the server for everyone (smoke, marks, sound)
    float slip = 0.0f;            // -1 locked .. 0 rolling .. 1 spinning
    float skid = 0.0f;            // 0..1: sliding sideways
    // Where it is now, on each side for itself (not replicated)
    float spin = 0.0f;            // radians it has rolled
    float steerAngle = 0.0f;      // radians to the right
    float lift = 0.0f;            // m above (+) or below (-) its place at rest
    uint32_t grounded = 0;
    WorldPosition contact;         // where it touches the ground (world space, while grounded)
};

// What everyone may know of a vehicle (dashboards, engine sound, brake lights). The server adds it to every Vehicle.
struct VehicleState {
    float steer = 0.0f;      // -1..1: how far the steering is turned now
    float throttle = 0.0f;   // -1..1
    float brake = 0.0f;      // 0..1
    float handbrake = 0.0f;  // 0..1
    float rpm = 0.0f;        // 0..1 of maxRpm
    int32_t gear = 0;        // -1 reverse, 0 neutral, 1..
    float speed = 0.0f;      // m/s forwards, on each side for itself (not replicated)
};

// Sensible values for a kind to start from (a road car, a 240 kg motorcycle, a tracked vehicle of 4 t).
inline Vehicle vehicleOf(VehicleKind kind) {
    Vehicle v;
    v.type = static_cast<uint32_t>(kind);
    if (kind == VehicleKind::Motorcycle) {
        v.maxTorque = 150.0f, v.maxRpm = 10000.0f, v.peakRpm = 7000.0f, v.engineInertia = 0.1f;
        v.gears = 6, v.firstGear = 2.27f, v.topGear = 0.88f, v.reverseGear = 4.0f, v.finalDrive = 4.8f;
        v.shiftUpRpm = 8000.0f, v.shiftDownRpm = 3000.0f, v.shiftTime = 0.2f, v.shiftDelay = 0.3f, v.clutchStrength = 2.0f;
        v.steerHalfSpeed = 0.0f, v.drag = 0.3f;  // (maxLean limits the steering)
    } else if (kind == VehicleKind::Tracked) {
        v.maxTorque = 500.0f, v.minRpm = 500.0f, v.maxRpm = 4000.0f, v.peakRpm = 2600.0f;
        v.gears = 4, v.firstGear = 4.0f, v.topGear = 1.0f, v.reverseGear = 4.0f, v.finalDrive = 6.0f;
        v.shiftUpRpm = 3500.0f, v.shiftDownRpm = 1000.0f, v.drag = 2.0f, v.steerTime = 0.3f;
    }
    return v;
}

inline constexpr const char* kVehicleName = "MultiEngine.Vehicle";
inline constexpr const char* kVehicleWheelName = "MultiEngine.VehicleWheel";
inline constexpr const char* kVehicleStateName = "MultiEngine.VehicleState";

// Steps of the values that go over the network: writing whole steps keeps a value that hardly changes from being sent.
// Signed ones have an exact 0.
inline constexpr float kVehicleSteerMax = -1.0f + 255.0f / 127.0f;  // 8 bits from -1
inline constexpr float kVehicleSlipMax = -1.0f + 15.0f / 7.0f;      // 4 bits from -1

// The driver's controls of one step (kCommandRate steps per second).
struct VehicleControls {
    float throttle = 0.0f, steer = 0.0f, brake = 0.0f, handbrake = 0.0f, clutch = 0.0f;
    int32_t gear = 0;
    bool operator==(const VehicleControls&) const = default;
};
inline VehicleControls controlsOf(const Vehicle& v) { return {v.throttle, v.steer, v.brake, v.handbrake, v.clutch, v.gear}; }

}  // namespace me
