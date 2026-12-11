#!/bin/sh
# Draws docs/diagrams/*.puml, each to an SVG beside it. Needs PlantUML:
#
#     PLANTUML_JAR=<plantuml.jar> scripts/diagrams.sh
#
# Without PLANTUML_JAR it runs `plantuml`.
set -e
cd "$(dirname "$0")/.."

if [ -n "$PLANTUML_JAR" ]; then
  set -- java -jar "$PLANTUML_JAR"
else
  set -- plantuml
fi

"$@" --svg -nometadata --no-error-image docs/diagrams/*.puml
