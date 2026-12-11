# Nix packaging

This directory contains Nix package definitions and integration metadata. `package.nix` defines the packaged compiler and its build inputs. Keep the derivation reproducible and verify it against the root `flake.nix` and `default.nix` entry points when changing build dependencies or install paths.
