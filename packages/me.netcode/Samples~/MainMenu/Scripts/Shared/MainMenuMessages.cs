using MultiEngine;

namespace Samples.MainMenu;

// The messages of the Main Menu sample: saving is the server's job (it has the whole game), so the
// client's "save" key asks it with a message and hears back.

/// <summary>A client asks the server to save the game into a slot.</summary>
[ServerRpc] public partial record SaveGameRequest(FixedString64 Slot);

/// <summary>The server's answer to <see cref="SaveGameRequest"/>.</summary>
[ClientRpc] public partial record SaveGameResult(FixedString64 Slot, bool Ok);
