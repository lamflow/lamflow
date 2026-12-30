pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}
dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        val localRepo = providers.gradleProperty("lamflowMavenRepo").orNull
            ?: file("../lamflow-android/build/maven-repo").absolutePath
        maven { url = file(localRepo).toURI() }
        google()
        mavenCentral()
    }
}
rootProject.name = "lamflow-prefab-smoke"
include(":app")
