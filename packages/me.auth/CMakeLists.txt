# Package me.auth: Project Settings > Auth in the editor. Everything else (verifying players, the
# client's sign-in) is C# (packages/me.auth/Managed) behind the netcode's me/replication/Auth.h.
me_add_package(
    EDITOR_TARGET me_auth_editor
    EDITOR_SOURCES editor/AuthEditor.cpp
    EDITOR_FACTORY createAuthEditor)
