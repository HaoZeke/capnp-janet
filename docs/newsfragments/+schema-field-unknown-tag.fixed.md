Schema load no longer applies the slot offset check to a field whose union tag is neither slot nor group.
Such a field with an offset past the data section now loads, as in Cap'n Proto 1.6.1.
