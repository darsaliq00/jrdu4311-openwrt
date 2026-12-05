# Hook the JRDU4311 into the rtl819x platform.sh (run on the build tree copy).
import sys
p = sys.argv[1]; s = open(p).read()
if 'jrdu_board' in s:
    sys.exit(0)
s = s.replace("REQUIRE_IMAGE_METADATA=1\n",
  "# The JRDU4311 bank image has no fwtool metadata; see jrdu4311.sh.\n"
  "if jrdu_board; then REQUIRE_IMAGE_METADATA=0; else REQUIRE_IMAGE_METADATA=1; fi\n", 1)
s = s.replace("platform_check_image() {\n",
  "platform_check_image() {\n\tjrdu_board && { jrdu_check_image \"$@\"; return $?; }\n", 1)
s = s.replace("platform_do_upgrade() {\n",
  "platform_do_upgrade() {\n\tjrdu_board && { jrdu_do_upgrade \"$@\"; return $?; }\n", 1)
s = s.replace("platform_copy_config() {\n",
  "platform_copy_config() {\n\tjrdu_board && { jrdu_copy_config; return 0; }\n", 1)
assert s.count('jrdu_') == 7, s.count('jrdu_')
open(p, 'w', newline='\n').write(s)
