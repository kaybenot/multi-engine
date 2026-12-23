# News on Discord

## Decision

The most important news from the project's repositories goes to its Discord server:

| News | Channel's secret | From |
|---|---|---|
| A release of the engine or the hub, with its changelog | `DISCORD_WEBHOOK_NEWS` | multi-engine, multi-engine-hub |
| A new package or a new version in the registry | `DISCORD_WEBHOOK_NEWS` | multi-engine-packages |
| A failed run on `main`: the failed jobs and the commit | `DISCORD_WEBHOOK_CI` | all three |

Two channels, because releases are for players and developers and failures are for maintainers. Both secrets may hold the
same URL. Cancelled runs (a newer push replaced them) and pull requests post nothing.

## Approaches considered

- **GitHub's own webhook to Discord** (`<webhook URL>/github`): no code, but its events cannot be narrowed to failures on
  `main`, and it knows nothing about packages in `index.json`.
- **A step at the end of each workflow**: a job that did not start or timed out would need its own handling in every workflow.
- **Chosen: one workflow, `discord.yml`, that follows the others** (`workflow_run`), with a small action
  (`.github/actions/discord`, Python standard library only) shared by the three repositories. A release published with
  `GITHUB_TOKEN` starts no `release` event, so the action looks for a release that the finished run published.

## Setup

1. In Discord, make two webhooks (Server Settings > Integrations > Webhooks), one for the channel with news and one for the
   channel with failures.
2. In **each** of the three repositories, save their URLs as repository secrets (Settings > Secrets and variables > Actions):
   `DISCORD_WEBHOOK_NEWS` and `DISCORD_WEBHOOK_CI`.
3. Actions > Discord > Run workflow posts a test message to both channels, and fails with the reason when a secret is
   missing or wrong.

A webhook URL is a secret: whoever has it can post. A leaked one is deleted in Discord and replaced. Without the secrets the
workflow posts nothing and stays green. Messages never mention anyone (`allowed_mentions`), so a commit title cannot ping
the server.
