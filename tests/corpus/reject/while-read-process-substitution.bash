while IFS= read -r -d '' json; do
  jq '.name' <<< "$json"
done < <(jq -n --raw-output0 '{name:"a b c"},{name:"d\ne\nf"}')
