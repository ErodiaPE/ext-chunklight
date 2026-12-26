# ext-chunklight

Native block and sky light calculation for PocketMine-MP.

- `chunklight_calculate()` lights a whole chunk after it was generated or loaded.
- `chunklight_propagate()` updates light when blocks are placed or broken.

PocketMine-MP (ErodiaPE fork) uses the extension when it is loaded and falls back to PHP otherwise. Both give the same results.

## Performance

| | PHP | chunklight |
|---|---|---|
| Light a chunk | 2.05 ms | 0.09 ms |
| Place and break a torch | 7.38 ms | 0.21 ms |
| Place and break glowstone | 9.35 ms | 0.24 ms |

Median of 3 runs on Windows, PHP 8.5.14 without JIT.

## Build

Linux, with the `phpize` of the PHP version that runs the server (thread-safe build):

```
phpize && ./configure && make && make test && make install
```

Then add `extension=chunklight` to `php.ini`. On Windows, put this folder in `ext/` of the PHP sources and configure with `--enable-chunklight=shared`.

## License

LGPL-3.0, like PocketMine-MP, which the algorithms come from.
