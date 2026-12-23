# Project goals

## G001: A player updates a port from inside it

A port that finds a newer version installs it when the player asks, and starts it. Success: one press
from "version X is out" to the new version running, with saves, settings and game files untouched.

## G002: An update never leaves a player without a working program

Success: whatever goes wrong, a later start runs a whole version, the old one or the new one.

## G003: Only the project's own releases are installed

Success: a package without the project's signature for this program, version and system is refused, also when
it is on the project's own release page.

## G004: One implementation for every port

Success: a port adds the target, four calls in `main` and its own menu row.

## Non-goals

- Drawing anything, or deciding when to restart.
- Updating what a launcher, a store or a package manager looks after.
- Downloading only the difference between two versions.
