public interface AIDefaultSpecialChild extends AIDefaultSpecialBase {
    default String pick() {
        return "child";
    }
}
