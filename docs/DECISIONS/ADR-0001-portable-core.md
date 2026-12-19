# ADR-0001: Portable C++ Sampler Core

- Status: Accepted
- Date: 2026-12-19

## Context
The previous prototype was coupled to a decompiled Android APK with no original application source. That made MIDI integration, app UI and audio routing difficult to maintain or validate. The new product must be independent and testable.

## Decision
Build a platform-independent C++20 sampler core, with separate audio/MIDI/UI adapters. Start with an offline renderer and Windows validation host; add Android Oboe integration after the core is stable.

## Consequences
- Core behavior can be tested without an Android device or Kontakt.
- UI, audio device and MIDI APIs do not leak into sampler logic.
- More up-front abstraction is required, but platform integration becomes replaceable.
- Kontakt parity remains a measured goal, not an assumed result.
