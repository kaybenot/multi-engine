// The account service of a Multi Engine game. Configuration: appsettings.json (section "Accounts"),
// environment variables, the command line. See README.md.
using AccountService;

var app = AccountServiceApp.Build(args);
await app.RunAsync();
