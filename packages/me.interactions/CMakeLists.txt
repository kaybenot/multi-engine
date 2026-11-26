# Package me.interactions: judging interactions as one of the parties saw them (docs/design/realtime-interactions.md):
# types and policies, the deferred queue, resolvers, the judge's prediction, the log; C# exports; the editor's
# settings page, the Interaction Debugger and the interaction_log tool.
me_add_package(
    TARGET me_interactions
    SOURCES
        src/Interactions.cpp
        src/InteractionsExports.cpp
        src/InteractionsPackage.cpp
    RUNTIME_FACTORY createInteractionsPackage
    EDITOR_TARGET me_interactions_editor
    EDITOR_SOURCES editor/InteractionsEditor.cpp editor/InteractionDebugger.cpp
    EDITOR_FACTORY createInteractionsEditor)
if(TARGET me_actions)  # optional: the source's action at the moment of contact (interrupted before / after)
    target_link_libraries(me_interactions PRIVATE me_actions)
    target_compile_definitions(me_interactions PRIVATE ME_INTERACTIONS_ACTIONS=1)
endif()
