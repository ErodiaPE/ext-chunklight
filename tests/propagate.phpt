--TEST--
chunklight_propagate() spreads and removes light across sections
--EXTENSIONS--
chunklight
--FILE--
<?php
$world = [];
$load = function(int $x, int $y, int $z) use (&$world) : ?array{
	return $y === 0 ? [$world["$x $z"] ?? str_repeat("\x00", 2048), 0, "", [0]] : null;
};
$level = function(int $x, int $y, int $z) use (&$world) : int{
	$index = (($x & 15) << 8) | (($z & 15) << 4) | ($y & 15);
	$byte = ord(($world[($x >> 4) . " " . ($z >> 4)] ?? str_repeat("\x00", 2048))[$index >> 1]);
	return ($byte >> (($index & 1) << 2)) & 15;
};
$apply = function(array $nodes) use (&$world, $load) : void{
	[$touched, $changes] = chunklight_propagate($nodes, [0 => 1], $load);
	var_dump($touched > 0, count($changes));
	foreach($changes as [$x, , $z, $light]){
		$world["$x $z"] = $light;
	}
};
$apply([[0, 5, 0, 14]]);
echo $level(0, 5, 0), " ", $level(-3, 5, 0), " ", $level(-3, 5, 2), " ", $level(0, 0, -4), " ", $level(13, 5, 0), " ", $level(14, 5, 0), "\n";
$apply([[0, 5, 0, 0]]);
var_dump(trim(implode("", $world), "\x00"));
var_dump(chunklight_propagate([[0, 5, 0, 12]], [0 => 1], fn() => null));

// Referenced words string reassigned by next loader call must not cause UAF, and duplicate nodes use last-write-wins.
$words = str_repeat("\x00", 512);
$refLoader = function(int $x, int $y, int $z) use (&$words) : ?array{
	if($y !== 0){
		return null;
	}
	$words = str_repeat(chr(($x & 1) ? 0 : 0), 512);
	$ref = &$words;
	return [str_repeat("\x00", 2048), 1, &$ref, [0, 1]];
};
[, $refChanges] = chunklight_propagate([[0, 5, 0, 15], [0, 5, 0, 5]], [0 => 1, 1 => 15], $refLoader);
var_dump(count($refChanges) === 4);

foreach([
	[[[0, 0, 0, 16]], $load],
	[[[0, 0, 0]], $load],
	[["x"], $load],
	[[[2147483647, 0, 0, 1]], $load],
	[[[0, 0, 0, 1]], fn() => ["short", 0, "", [0]]],
	[[[0, 0, 0, 1]], fn() => [str_repeat("\x00", 2048), 7, "", [0]]],
	[[[0, 0, 0, 1]], fn() => [str_repeat("\x00", 2048), 1 << 32, "", [0]]],
	[[[0, 0, 0, 1]], fn() => [str_repeat("\x00", 2048), 0, "", []]],
	[[[0, 0, 0, 1]], fn() => throw new RuntimeException("from the loader")],
] as [$nodes, $loader]){
	try{
		chunklight_propagate($nodes, [], $loader);
	}catch(Exception|Error $e){
		echo get_class($e), ": ", $e->getMessage(), "\n";
	}
}
?>
--EXPECT--
bool(true)
int(4)
14 11 9 5 1 0
bool(true)
int(4)
string(0) ""
array(2) {
  [0]=>
  int(0)
  [1]=>
  array(0) {
  }
}
bool(true)
ValueError: Light level must be between 0 and 15
ValueError: Light nodes must contain x, y, z and a light level
ValueError: Light nodes must be arrays
ValueError: Light node coordinates are out of range
ValueError: The section loader returned invalid data
ValueError: Invalid bits per block
ValueError: The section loader returned invalid data
ValueError: Block palette cannot be empty
RuntimeException: from the loader
