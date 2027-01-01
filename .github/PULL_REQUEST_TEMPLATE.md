## Summary
<!-- Briefly describe what this PR fixes or adds -->

## Related Issue
<!-- Closes #... (if applicable) -->

## Type of Change
- [ ] Bug fix
- [ ] New feature / optimization
- [ ] Documentation / translation
- [ ] CI / build / repository tooling

## Checklist
- [ ] No AI `Co-Authored-By` trailers (e.g. Claude / `@anthropic.com`, Copilot, Cursor, Codex, Gemini) in commit messages or PR description
- [ ] No proprietary AMD binaries, extracted weights, `.bin` shader packs, `.dll`, or `.log` files are staged
- [ ] No personal file paths or usernames exist in code, comments, or test fixtures
- [ ] `scripts/build.ps1` compiles cleanly and passes the zero-MinGW-DLL `objdump -p` audit
- [ ] Live DX12 verification / `tests/test_mfg_swapchain.cpp` compiles and passes (`devRem=0x00000000`) when source code was modified
