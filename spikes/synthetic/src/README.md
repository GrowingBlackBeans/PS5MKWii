The synthetic-DOL product has no sources of its own: `prebuild.sh` compiles WiiCompiled's product (its runtime,
aurora and libraries, and the translated synthetic DOL) for the PS5. Its `main()` is WiiCompiled's.
`../frames/` draws frames just before the product shuts aurora down, since the synthetic game draws none.
