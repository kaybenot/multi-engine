// Registration of the vehicle components (me/physics/VehicleComponents.h).
#include "me/physics/VehicleComponents.h"

#include "me/physics/JoltPhysics.h"

namespace me {

void registerVehicleComponents(ComponentRegistry& registry) {
    // What a vehicle is made of goes to clients once: its driver's client simulates it too. The controls do not (the
    // driver's client sends them, VehicleNet.h).
    registry.add<Vehicle>(kVehicleName, {
                                            ME_FIELD(Vehicle, type, UInt, Reliable),
                                            ME_FIELD(Vehicle, throttle, Float, None),
                                            ME_FIELD(Vehicle, steer, Float, None),
                                            ME_FIELD(Vehicle, brake, Float, None),
                                            ME_FIELD(Vehicle, handbrake, Float, None),
                                            ME_FIELD(Vehicle, clutch, Float, None),
                                            ME_FIELD(Vehicle, gear, Int, None),
                                            ME_FIELD(Vehicle, engineOn, UInt, Reliable),
                                            ME_FIELD(Vehicle, maxTorque, Float, Reliable),
                                            ME_FIELD(Vehicle, minRpm, Float, Reliable),
                                            ME_FIELD(Vehicle, maxRpm, Float, Reliable),
                                            ME_FIELD(Vehicle, peakRpm, Float, Reliable),
                                            ME_FIELD(Vehicle, torqueAtMin, Float, Reliable),
                                            ME_FIELD(Vehicle, torqueAtMax, Float, Reliable),
                                            ME_FIELD(Vehicle, engineInertia, Float, Reliable),
                                            ME_FIELD(Vehicle, engineDamping, Float, Reliable),
                                            ME_FIELD(Vehicle, manualGears, UInt, Reliable),
                                            ME_FIELD(Vehicle, autoReverse, UInt, Reliable),
                                            ME_FIELD(Vehicle, gears, UInt, Reliable),
                                            ME_FIELD(Vehicle, firstGear, Float, Reliable),
                                            ME_FIELD(Vehicle, topGear, Float, Reliable),
                                            ME_FIELD(Vehicle, reverseGear, Float, Reliable),
                                            ME_FIELD(Vehicle, gearRatios, String, Reliable),
                                            ME_FIELD(Vehicle, finalDrive, Float, Reliable),
                                            ME_FIELD(Vehicle, shiftUpRpm, Float, Reliable),
                                            ME_FIELD(Vehicle, shiftDownRpm, Float, Reliable),
                                            ME_FIELD(Vehicle, shiftTime, Float, Reliable),
                                            ME_FIELD(Vehicle, clutchTime, Float, Reliable),
                                            ME_FIELD(Vehicle, shiftDelay, Float, Reliable),
                                            ME_FIELD(Vehicle, clutchStrength, Float, Reliable),
                                            ME_FIELD(Vehicle, wheelSlipRatio, Float, Reliable),
                                            ME_FIELD(Vehicle, axleSlipRatio, Float, Reliable),
                                            ME_FIELD(Vehicle, tractionControl, Float, Reliable),
                                            ME_FIELD(Vehicle, steerTime, Float, Reliable),
                                            ME_FIELD(Vehicle, steerHalfSpeed, Float, Reliable),
                                            ME_FIELD(Vehicle, downforce, Float, Reliable),
                                            ME_FIELD(Vehicle, drag, Float, Reliable),
                                            ME_FIELD(Vehicle, maxTilt, Float, Reliable),
                                            ME_FIELD(Vehicle, balance, UInt, Reliable),
                                            ME_FIELD(Vehicle, maxLean, Float, Reliable),
                                            ME_FIELD(Vehicle, leanFrequency, Float, Reliable),
                                            ME_FIELD(Vehicle, leanDamping, Float, Reliable),
                                            ME_FIELD(Vehicle, trackInertia, Float, Reliable),
                                            ME_FIELD(Vehicle, trackDamping, Float, Reliable),
                                            ME_FIELD(Vehicle, trackTurn, Float, Reliable),
                                            ME_FIELD(Vehicle, pivotSpeed, Float, Reliable),
                                        });
    registry.add<VehicleWheel>(kVehicleWheelName, {
                                                      ME_FIELD_ENTITY(VehicleWheel, vehicle, Reliable),
                                                      ME_FIELD(VehicleWheel, position, Vec3, Reliable),
                                                      ME_FIELD(VehicleWheel, bone, String, Reliable),
                                                      ME_FIELD(VehicleWheel, radius, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, width, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, inertia, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, travelUp, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, travelDown, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, springFrequency, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, springDamping, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, antiRoll, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, maxSteer, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, drive, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, brakeTorque, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, handbrakeTorque, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, grip, Float, Reliable),
                                                      ME_FIELD(VehicleWheel, sideGrip, Float, Reliable),
                                                      ME_FIELD_Q(VehicleWheel, slip, Float, Unreliable, 4, -1.0f, kVehicleSlipMax),
                                                      ME_FIELD_Q(VehicleWheel, skid, Float, Unreliable, 4, 0.0f, 1.0f),
                                                      ME_FIELD(VehicleWheel, spin, Float, None),
                                                      ME_FIELD(VehicleWheel, steerAngle, Float, None),
                                                      ME_FIELD(VehicleWheel, lift, Float, None),
                                                      ME_FIELD(VehicleWheel, grounded, UInt, None),
                                                      ME_FIELD(VehicleWheel, contact, Vec3, None),
                                                  });
    registry.add<VehicleState>(kVehicleStateName, {
                                                      ME_FIELD_Q(VehicleState, steer, Float, Unreliable, 8, -1.0f, kVehicleSteerMax),
                                                      ME_FIELD_Q(VehicleState, throttle, Float, Unreliable, 4, -1.0f, kVehicleSlipMax),
                                                      ME_FIELD_Q(VehicleState, brake, Float, Unreliable, 4, 0.0f, 1.0f),
                                                      ME_FIELD_Q(VehicleState, handbrake, Float, Unreliable, 4, 0.0f, 1.0f),
                                                      ME_FIELD_Q(VehicleState, rpm, Float, Unreliable, 8, 0.0f, 1.0f),
                                                      ME_FIELD(VehicleState, gear, Int, Unreliable),
                                                      ME_FIELD(VehicleState, speed, Float, None),
                                                  });
    registry.setCategory(kVehicleName, "Physics");
    registry.setCategory(kVehicleWheelName, "Physics");
    registry.setCategory(kVehicleStateName, "Physics");
}

}  // namespace me
