--TEST--
chunklight_calculate() lights a chunk like PocketMine-MP does
--EXTENSIONS--
chunklight
--FILE--
<?php
// FastChunkSerializer layout: flags, section count, then for each section its Y, empty block, layers and biomes
function terrain(int $sections) : string{
	$biomes = "\x00" . pack("N", 4) . pack("V", 1);
	$result = "\x00" . chr($sections);
	for($y = 0; $y < $sections; ++$y){
		$result .= chr($y) . pack("N", 0);
		if($y === 0){
			// one bit per block: stone (1) at y=0-7 of every column, lamps (2) above it
			$result .= "\x01\x01" . str_repeat("\xff\x00", 256) . pack("N", 8) . pack("V2", 2, 1) . $biomes;
		}else{
			$result .= "\x00" . $biomes;
		}
	}
	return $result;
}
$filters = [0 => 0, 1 => 15, 2 => 1];
$emitters = [2 => 14];

[$heights, $sky, $block] = chunklight_calculate(terrain(2), 0, 1, $filters, $emitters, [1 => true]);
var_dump(array_unique(unpack("s*", $heights)));
var_dump(strlen($sky), strlen($block));
var_dump($sky[-1] === "\x0f"); // the upper section is fully lit by the sky
var_dump(ord($block[1]) , ord($block[1 + 4])); // stone blocks light, lamps emit it

var_dump(chunklight_calculate(terrain(1), 0, 1, $filters, $emitters, []));
foreach(["", substr(terrain(2), 0, -1), substr(terrain(2), 0, 50)] as $truncated){
	try{
		chunklight_calculate($truncated, 0, 1, $filters, $emitters, []);
	}catch(ValueError $e){
		echo $e->getMessage(), "\n";
	}
}
?>
--EXPECT--
array(1) {
  [1]=>
  int(8)
}
int(2050)
int(4098)
bool(true)
int(0)
int(238)
NULL
Unexpected end of terrain data
Unexpected end of terrain data
Unexpected end of terrain data
