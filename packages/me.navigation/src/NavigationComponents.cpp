#include "me/navigation/NavigationComponents.h"

#include "me/world/ComponentRegistry.h"

namespace me {

void registerNavigationComponents(ComponentRegistry& registry) {
    // Nothing is sent to clients: the server moves agents, clients see their Transform.
    registry.add<NavAgent>(kNavAgentName, {
                                              ME_FIELD(NavAgent, agentType, UInt, None),
                                              ME_FIELD(NavAgent, speed, Float, None),
                                              ME_FIELD(NavAgent, acceleration, Float, None),
                                              ME_FIELD(NavAgent, angularSpeed, Float, None),
                                              ME_FIELD(NavAgent, stoppingDistance, Float, None),
                                              ME_FIELD(NavAgent, areaMask, UInt, None),
                                              ME_FIELD(NavAgent, motion, UInt, None),
                                              ME_FIELD(NavAgent, avoidancePriority, UInt, None),
                                              ME_FIELD(NavAgent, quality, UInt, None),
                                              ME_FIELD(NavAgent, autoTraverseLinks, UInt, None),
                                              ME_FIELD(NavAgent, reserved, UInt, None),
                                          });
    registry.add<NavDestination>(kNavDestinationName, {
                                                          ME_FIELD(NavDestination, target, Vec3, None),
                                                          ME_FIELD(NavDestination, version, UInt, None),
                                                          ME_FIELD(NavDestination, mode, UInt, None),
                                                      });
    registry.add<NavAgentState>(kNavAgentStateName, {
                                                        ME_FIELD(NavAgentState, status, UInt, None),
                                                        ME_FIELD(NavAgentState, failReason, UInt, None),
                                                        ME_FIELD(NavAgentState, poly, UInt, None),
                                                        ME_FIELD(NavAgentState, desiredVelocity, Vec3, None),
                                                        ME_FIELD(NavAgentState, velocity, Vec3, None),
                                                        ME_FIELD(NavAgentState, remainingDistance, Float, None),
                                                        ME_FIELD(NavAgentState, path, UInt, None),
                                                        ME_FIELD(NavAgentState, link, UInt, None),
                                                        ME_FIELD(NavAgentState, reserved, UInt, None),
                                                    });
    registry.add<NavObstacle>(kNavObstacleName, {
                                                    ME_FIELD(NavObstacle, shape, UInt, None),
                                                    ME_FIELD(NavObstacle, size, Vec3, None),
                                                    ME_FIELD(NavObstacle, carve, UInt, None),
                                                    ME_FIELD(NavObstacle, moveThreshold, Float, None),
                                                });
    registry.add<NavModifier>(kNavModifierName, {
                                                    ME_FIELD(NavModifier, shape, UInt, None),
                                                    ME_FIELD(NavModifier, size, Vec3, None),
                                                    ME_FIELD(NavModifier, mode, UInt, None),
                                                    ME_FIELD(NavModifier, area, UInt, None),
                                                    ME_FIELD(NavModifier, agentTypes, UInt, None),
                                                });
    registry.add<NavLink>(kNavLinkName, {
                                            ME_FIELD(NavLink, start, Vec3, None),
                                            ME_FIELD(NavLink, end, Vec3, None),
                                            ME_FIELD(NavLink, width, Float, None),
                                            ME_FIELD(NavLink, bidirectional, UInt, None),
                                            ME_FIELD(NavLink, area, UInt, None),
                                            ME_FIELD(NavLink, agentTypes, UInt, None),
                                            ME_FIELD(NavLink, autoTraverse, UInt, None),
                                        });
    // Static volumes and links are loaded by the server too: SetAreaEnabled switches the polygons of a
    // NavModifier, agents get on NavLinks.
    registry.setServerStatic(kNavModifierName);
    registry.setServerStatic(kNavLinkName);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kNavAgentName, "Navigation");
    registry.setCategory(kNavDestinationName, "Navigation");
    registry.setCategory(kNavAgentStateName, "Navigation");
    registry.setCategory(kNavObstacleName, "Navigation");
    registry.setCategory(kNavModifierName, "Navigation");
    registry.setCategory(kNavLinkName, "Navigation");
}

}  // namespace me
